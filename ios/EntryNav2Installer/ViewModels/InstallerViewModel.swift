import Foundation
import InstallerCore
import SwiftUI

@MainActor
final class OneShotPrompt<Payload>: Identifiable {
    let id = UUID()
    let payload: Payload
    private var resolved = false
    private let handler: (Bool) -> Void

    init(payload: Payload, handler: @escaping (Bool) -> Void) {
        self.payload = payload
        self.handler = handler
    }

    func resolve(_ approved: Bool) {
        guard !resolved else { return }
        resolved = true
        handler(approved)
    }
}

typealias PendingHostKeyPrompt = OneShotPrompt<HostKeyRecord>
typealias PendingConfirmation = OneShotPrompt<StepConfirmationRequest>

extension OneShotPrompt where Payload == HostKeyRecord {
    var record: HostKeyRecord { payload }
}

extension OneShotPrompt where Payload == StepConfirmationRequest {
    var request: StepConfirmationRequest { payload }
}

@MainActor
final class InstallerViewModel: ObservableObject {
    @Published var host: String = ConnectionConfig.defaultHost {
        didSet {
            if oldValue != host {
                loadSavedPassword(for: host)
            }
        }
    }
    @Published var portText: String = "\(ConnectionConfig.defaultPort)"
    @Published var username: String = ConnectionConfig.defaultUsername
    @Published var password: String = ""
    @Published var rememberPassword: Bool = false

    @Published private(set) var isConnected: Bool = false
    @Published private(set) var isBusy: Bool = false
    @Published private(set) var isDiscovering: Bool = false
    @Published private(set) var killSwitchActive: Bool? = nil

    @Published private(set) var latestRelease: ResolvedReleaseBundle?
    @Published private(set) var downloadedRelease: DownloadedRelease?
    @Published private(set) var stepStatuses: [InstallStepID: StepStatus] = Dictionary(
        uniqueKeysWithValues: InstallStepID.allCases.map { ($0, .pending) }
    )
    @Published private(set) var logs: [String] = []
    @Published var errorMessage: String?

    @Published var pendingHostKey: PendingHostKeyPrompt?
    @Published var pendingConfirmation: PendingConfirmation?

    let keychain = KeychainStore()
    let sshClient: CitadelSSHClient
    private let releaseDownloader = ReleaseDownloader()

    init() {
        let hostKeyStore = KeychainHostKeyStore(keychain: KeychainStore())
        self.sshClient = CitadelSSHClient(hostKeyStore: hostKeyStore)
        loadSavedPassword(for: ConnectionConfig.defaultHost)
    }

    private func loadSavedPassword(for targetHost: String) {
        if let saved = keychain.loadPassword(for: targetHost) {
            password = saved
            rememberPassword = true
        }
    }

    func appendLog(_ text: String) {
        let parts = text.split(omittingEmptySubsequences: false, whereSeparator: \.isNewline)
        for p in parts where !p.isEmpty {
            logs.append(String(p))
        }
    }

    func clearLogs() {
        logs.removeAll()
    }

    func discoverHeadUnit() async {
        isDiscovering = true
        defer { isDiscovering = false }
        appendLog("Probing ENET link-local network for head unit SSH...")
        let discovery = HeadUnitDiscovery(prober: NWPortProber())
        if let found = await discovery.discover() {
            host = found.host
            portText = "\(found.port)"
            appendLog("Found head unit at \(found.host):\(found.port) (\(found.source))")
        } else {
            appendLog("No head unit found on 169.254.x.x. Ensure ENET cable + Ethernet adapter are connected.")
        }
    }

    func connect() async {
        errorMessage = nil
        let port = Int(portText) ?? ConnectionConfig.defaultPort
        let config = ConnectionConfig(host: host, port: port, username: username)

        isBusy = true
        defer { isBusy = false }

        do {
            try config.validate()
            appendLog("Connecting to \(config.username)@\(config.host):\(config.port)...")
            try await sshClient.connect(
                config: config,
                password: password,
                onUnknownHostKey: { [weak self] record in
                    guard let self else { return false }
                    return await self.askUserToTrustHostKey(record)
                }
            )
            isConnected = true
            appendLog("SSH connected.")

            if rememberPassword && !password.isEmpty {
                do {
                    try keychain.savePassword(password, for: config.host)
                } catch {
                    appendLog("Warning: could not save password to Keychain (\(error.localizedDescription)).")
                }
            } else {
                keychain.deletePassword(for: config.host)
            }

            await refreshKillSwitchStatus()
        } catch {
            isConnected = false
            errorMessage = error.localizedDescription
            appendLog("Connection failed: \(error.localizedDescription)")
        }
    }

    func disconnect() async {
        await sshClient.disconnect()
        isConnected = false
        killSwitchActive = nil
        appendLog("Disconnected.")
    }

    func fetchAndVerifyRelease() async {
        errorMessage = nil
        isBusy = true
        defer { isBusy = false }

        do {
            appendLog("Checking latest EntryNav2-CarPlay release on GitHub...")
            let bundle = try await releaseDownloader.fetchLatestBundle()
            latestRelease = bundle
            appendLog("Downloading \(bundle.archiveAsset.name) and SHA256SUMS...")
            let verified = try await releaseDownloader.downloadAndVerify(bundle)
            downloadedRelease = verified
            appendLog("Verified \(bundle.tagName) (SHA-256: \(verified.sha256Hex.prefix(16))...)")
        } catch {
            errorMessage = error.localizedDescription
            appendLog("Release error: \(error.localizedDescription)")
        }
    }

    func runInstallPipeline() async {
        guard isConnected else {
            errorMessage = "Connect to the head unit first."
            return
        }
        guard let downloadedRelease else {
            errorMessage = "Download and verify the latest release first."
            return
        }

        errorMessage = nil
        isBusy = true
        defer { isBusy = false }

        for step in InstallStepID.allCases {
            stepStatuses[step] = .pending
        }

        let installer = CarPlayInstaller(client: sshClient)
        do {
            _ = try await installer.runInstallPipeline(
                archiveData: downloadedRelease.archiveData,
                confirm: { [weak self] req in
                    guard let self else { return false }
                    return await self.askUserConfirmation(req)
                },
                onStepUpdate: { [weak self] step, status in
                    await MainActor.run {
                        self?.stepStatuses[step] = status
                    }
                },
                onLog: { [weak self] text in
                    await MainActor.run {
                        self?.appendLog(text)
                    }
                }
            )
            if case .passed = stepStatuses[.reboot] {
                await sshClient.disconnect()
                isConnected = false
                killSwitchActive = nil
            }
            appendLog("Install flow completed.")
        } catch {
            errorMessage = error.localizedDescription
            appendLog("Install stopped: \(error.localizedDescription)")
        }
    }

    func refreshKillSwitchStatus() async {
        guard isConnected else { return }
        let installer = CarPlayInstaller(client: sshClient)
        killSwitchActive = try? await installer.isKillSwitchActive()
    }

    func toggleKillSwitch(enable: Bool) async {
        guard isConnected else { return }
        isBusy = true
        defer { isBusy = false }

        let installer = CarPlayInstaller(client: sshClient)
        do {
            try await installer.setKillSwitch(
                enabled: enable,
                confirm: { [weak self] req in
                    guard let self else { return false }
                    return await self.askUserConfirmation(req)
                },
                onLog: { [weak self] text in
                    await MainActor.run { self?.appendLog(text) }
                }
            )
            await refreshKillSwitchStatus()
            appendLog(enable ? "Kill switch ENABLED." : "Kill switch DISABLED.")
        } catch {
            errorMessage = error.localizedDescription
        }
    }

    func runUninstall(keepData: Bool) async {
        guard isConnected else { return }
        isBusy = true
        defer { isBusy = false }

        let installer = CarPlayInstaller(client: sshClient)
        do {
            try await installer.runUninstall(
                keepData: keepData,
                confirm: { [weak self] req in
                    guard let self else { return false }
                    return await self.askUserConfirmation(req)
                },
                onLog: { [weak self] text in
                    await MainActor.run { self?.appendLog(text) }
                }
            )
            appendLog("Uninstall complete. Reboot the head unit to finish rollback.")
        } catch {
            errorMessage = error.localizedDescription
        }
    }

    private func askUserToTrustHostKey(_ record: HostKeyRecord) async -> Bool {
        pendingHostKey?.resolve(false)
        return await withCheckedContinuation { continuation in
            pendingHostKey = PendingHostKeyPrompt(payload: record) { [weak self] approved in
                self?.pendingHostKey = nil
                continuation.resume(returning: approved)
            }
        }
    }

    func askUserConfirmation(_ request: StepConfirmationRequest) async -> Bool {
        pendingConfirmation?.resolve(false)
        return await withCheckedContinuation { continuation in
            pendingConfirmation = PendingConfirmation(payload: request) { [weak self] approved in
                self?.pendingConfirmation = nil
                continuation.resume(returning: approved)
            }
        }
    }
}
