import InstallerCore
import SwiftUI

struct CarPlayTabView: View {
    @EnvironmentObject private var installerVM: InstallerViewModel
    @EnvironmentObject private var networkMonitor: EthernetNetworkMonitor

    @State private var showConfigEditor = false
    @State private var showDiagnostics = false
    @State private var showHelp = false
    @State private var keepDataOnUninstall = true

    var body: some View {
        NavigationStack {
            List {
                connectionSection
                releaseSection
                installPipelineSection
                toolsSection
                consoleSection
            }
            .navigationTitle("EntryNav2 CarPlay")
            .toolbar {
                ToolbarItem(placement: .topBarTrailing) {
                    Button {
                        showHelp = true
                    } label: {
                        Image(systemName: "questionmark.circle")
                    }
                    .accessibilityLabel("Troubleshooting Help")
                }
            }
            .sheet(isPresented: $showConfigEditor) {
                ConfigEditorView()
            }
            .sheet(isPresented: $showDiagnostics) {
                DiagnosticsView()
            }
            .sheet(isPresented: $showHelp) {
                HelpView()
            }
        }
    }

    private var connectionSection: some View {
        Section("Head Unit Connection (ENET)") {
            HStack {
                Image(systemName: networkMonitor.hasWiredEthernet ? "cable.connector" : "exclamationmark.triangle")
                    .foregroundStyle(networkMonitor.hasWiredEthernet ? .green : .orange)
                Text(networkMonitor.statusDescription)
                    .font(.footnote)
                    .foregroundStyle(.secondary)
            }

            HStack {
                TextField("Host IP", text: $installerVM.host)
                    .keyboardType(.decimalPad)
                    .textInputAutocapitalization(.never)
                    .autocorrectionDisabled()
                TextField("Port", text: $installerVM.portText)
                    .keyboardType(.numberPad)
                    .frame(width: 64)
                    .multilineTextAlignment(.trailing)
            }

            TextField("Username", text: $installerVM.username)
                .textInputAutocapitalization(.never)
                .autocorrectionDisabled()

            SecureField("Root SSH Password", text: $installerVM.password)
                .textContentType(.password)
                .textInputAutocapitalization(.never)
                .autocorrectionDisabled()

            Toggle("Save password in device-only Keychain", isOn: $installerVM.rememberPassword)
                .font(.subheadline)

            HStack {
                Button {
                    Task { await installerVM.discoverHeadUnit() }
                } label: {
                    Label(installerVM.isDiscovering ? "Probing..." : "Find Head Unit", systemImage: "magnifyingglass")
                }
                .disabled(installerVM.isDiscovering || installerVM.isBusy)

                Spacer()

                if installerVM.isConnected {
                    Button("Disconnect", role: .destructive) {
                        Task { await installerVM.disconnect() }
                    }
                    .buttonStyle(.bordered)
                } else {
                    Button("Connect") {
                        Task { await installerVM.connect() }
                    }
                    .buttonStyle(.borderedProminent)
                    .disabled(installerVM.isBusy || installerVM.password.isEmpty)
                }
            }

            if let error = installerVM.errorMessage {
                Text(error)
                    .font(.footnote)
                    .foregroundStyle(.red)
            }
        }
    }

    private var releaseSection: some View {
        Section("Official Release") {
            if let downloaded = installerVM.downloadedRelease {
                VStack(alignment: .leading, spacing: 4) {
                    Label("Verified \(downloaded.bundle.tagName)", systemImage: "checkmark.seal.fill")
                        .foregroundStyle(.green)
                        .font(.headline)
                    Text(downloaded.bundle.archiveAsset.name)
                        .font(.caption)
                        .foregroundStyle(.secondary)
                    Text("SHA-256: \(downloaded.sha256Hex.prefix(24))...")
                        .font(.caption2.monospaced())
                        .foregroundStyle(.secondary)
                }
            } else {
                Text("Download the latest release over Wi-Fi or cellular before connecting to the car's ENET cable.")
                    .font(.footnote)
                    .foregroundStyle(.secondary)
            }

            Button {
                Task { await installerVM.fetchAndVerifyRelease() }
            } label: {
                Label(
                    installerVM.downloadedRelease == nil ? "Download & Verify Latest Release" : "Re-check Latest Release",
                    systemImage: "arrow.down.circle"
                )
            }
            .disabled(installerVM.isBusy)
        }
    }

    private var installPipelineSection: some View {
        Section("Install Pipeline (Safe Mode)") {
            ForEach(InstallStepID.allCases) { step in
                HStack {
                    statusIcon(for: installerVM.stepStatuses[step] ?? .pending)
                    VStack(alignment: .leading, spacing: 2) {
                        Text(step.title)
                            .font(.subheadline)
                        if case .failed(let msg) = installerVM.stepStatuses[step] {
                            Text(msg).font(.caption).foregroundStyle(.red).lineLimit(2)
                        } else if case .warning(let msg) = installerVM.stepStatuses[step] {
                            Text(msg).font(.caption).foregroundStyle(.orange)
                        }
                    }
                }
            }

            Button {
                Task { await installerVM.runInstallPipeline() }
            } label: {
                Label("Run Guided Install", systemImage: "play.fill")
                    .frame(maxWidth: .infinity)
            }
            .buttonStyle(.borderedProminent)
            .disabled(!installerVM.isConnected || installerVM.downloadedRelease == nil || installerVM.isBusy)
        }
    }

    private var toolsSection: some View {
        Section("Manage & Diagnostics") {
            Button {
                showConfigEditor = true
            } label: {
                Label("Edit carplay.conf", systemImage: "slider.horizontal.3")
            }
            .disabled(!installerVM.isConnected)

            Button {
                showDiagnostics = true
            } label: {
                Label("Live Logs & Redacted Report", systemImage: "doc.text.magnifyingglass")
            }
            .disabled(!installerVM.isConnected)

            if let ks = installerVM.killSwitchActive {
                HStack {
                    Label(
                        ks ? "Kill Switch: ACTIVE" : "Kill Switch: Inactive",
                        systemImage: ks ? "hand.raised.fill" : "checkmark.shield"
                    )
                    .foregroundStyle(ks ? .orange : .primary)
                    Spacer()
                    Button(ks ? "Disable" : "Enable") {
                        Task { await installerVM.toggleKillSwitch(enable: !ks) }
                    }
                    .buttonStyle(.bordered)
                    .disabled(installerVM.isBusy)
                }
            }

            Toggle("Keep /var/local/data/CarPlay on uninstall", isOn: $keepDataOnUninstall)
                .font(.subheadline)

            Button(role: .destructive) {
                Task { await installerVM.runUninstall(keepData: keepDataOnUninstall) }
            } label: {
                Label("Uninstall (Dry-run + Rollback)", systemImage: "trash")
            }
            .disabled(!installerVM.isConnected || installerVM.isBusy)
        }
    }

    private var consoleSection: some View {
        Section {
            if installerVM.logs.isEmpty {
                Text("No output yet.")
                    .font(.caption.monospaced())
                    .foregroundStyle(.secondary)
            } else {
                ScrollView {
                    LazyVStack(alignment: .leading, spacing: 2) {
                        ForEach(Array(installerVM.logs.enumerated()), id: \.offset) { _, line in
                            Text(line)
                                .font(.caption2.monospaced())
                                .textSelection(.enabled)
                        }
                    }
                    .frame(maxWidth: .infinity, alignment: .leading)
                }
                .frame(minHeight: 120, maxHeight: 240)
            }
        } header: {
            HStack {
                Text("Console Output")
                Spacer()
                if !installerVM.logs.isEmpty {
                    Button("Clear") { installerVM.clearLogs() }
                        .font(.caption)
                }
            }
        }
    }

    @ViewBuilder
    private func statusIcon(for status: StepStatus) -> some View {
        switch status {
        case .pending:
            Image(systemName: "circle").foregroundStyle(.secondary)
        case .running:
            ProgressView().controlSize(.small)
        case .passed:
            Image(systemName: "checkmark.circle.fill").foregroundStyle(.green)
        case .warning:
            Image(systemName: "exclamationmark.triangle.fill").foregroundStyle(.orange)
        case .failed:
            Image(systemName: "xmark.octagon.fill").foregroundStyle(.red)
        case .cancelled:
            Image(systemName: "minus.circle").foregroundStyle(.secondary)
        }
    }
}
