import Foundation

public enum InstallStepID: String, CaseIterable, Sendable, Identifiable {
    case uploadAndUnpack = "upload_unpack"
    case compatCheck = "compat_check"
    case dryRun = "dry_run"
    case safeInstall = "safe_install"
    case reboot = "reboot"

    public var id: String { rawValue }

    public var title: String {
        switch self {
        case .uploadAndUnpack: return "Upload & unpack release"
        case .compatCheck: return "Compatibility check (--compat)"
        case .dryRun: return "Dry-run preview (--dry-run)"
        case .safeInstall: return "Install safe mode (--mode safe)"
        case .reboot: return "Reboot head unit"
        }
    }

    public var mutatesCar: Bool {
        switch self {
        case .uploadAndUnpack, .compatCheck, .dryRun:
            return false
        case .safeInstall, .reboot:
            return true
        }
    }
}

public enum StepStatus: Equatable, Sendable {
    case pending
    case running
    case passed
    case warning(String)
    case failed(String)
    case cancelled
}

public enum CarPlayInstallerError: Error, Equatable, LocalizedError, Sendable {
    case userCancelled(InstallStepID)
    case compatBlocked([String])
    case stepFailed(step: InstallStepID, exitCode: Int32, summary: String)

    public var errorDescription: String? {
        switch self {
        case .userCancelled(let step):
            return "Cancelled before '\(step.title)'."
        case .compatBlocked(let blocks):
            return "Compatibility check reported @block (\(blocks.count) blocker(s)); installation aborted."
        case .stepFailed(let step, let exitCode, let summary):
            return "Step '\(step.title)' failed (exit \(exitCode)): \(summary)"
        }
    }
}

public struct StepConfirmationRequest: Equatable, Sendable {
    public let title: String
    public let message: String
    public let commandPreview: String

    public init(title: String, message: String, commandPreview: String) {
        self.title = title
        self.message = message
        self.commandPreview = commandPreview
    }
}

public actor OutputLogBuffer {
    private var lines: [String] = []

    public init() {}

    public func append(_ text: String) {
        let split = text.split(omittingEmptySubsequences: false, whereSeparator: \.isNewline)
        for piece in split where !piece.isEmpty {
            lines.append(String(piece))
        }
    }

    public func snapshot() -> [String] {
        lines
    }
}

public struct CarPlayInstaller: Sendable {
    public typealias ConfirmHandler = @Sendable (StepConfirmationRequest) async -> Bool
    public typealias StepUpdateHandler = @Sendable (InstallStepID, StepStatus) async -> Void
    public typealias LogHandler = @Sendable (String) async -> Void

    private let client: any SSHClientProtocol

    public init(client: any SSHClientProtocol) {
        self.client = client
    }

    /// Runs the full verified CarPlay install pipeline:
    /// 1. Upload verified tarball to `/tmp` & unpack to `/tmp/carplay-stage`
    /// 2. Run `--compat` (abort immediately on any `@block`)
    /// 3. Run `install.sh --mode safe --dry-run`
    /// 4. Ask confirmation, then run `install.sh --mode safe`
    /// 5. Ask confirmation, then run `systemctl reboot`
    public func runInstallPipeline(
        archiveData: Data,
        confirm: @escaping ConfirmHandler,
        onStepUpdate: @escaping StepUpdateHandler,
        onLog: @escaping LogHandler
    ) async throws -> CompatReport {
        // Step 1: Upload & unpack into /tmp (non-persistent staging)
        await onStepUpdate(.uploadAndUnpack, .running)
        await onLog("Uploading verified release archive (\(archiveData.count) bytes)...")
        try await client.upload(data: archiveData, remotePath: CarPlayCommands.remoteArchivePath)
        let unpack = try await client.execute(CarPlayCommands.unpackStage, onOutput: onLog)
        guard unpack.succeeded else {
            let msg = unpack.combinedOutput.trimmingCharacters(in: .whitespacesAndNewlines)
            await onStepUpdate(.uploadAndUnpack, .failed(msg))
            throw CarPlayInstallerError.stepFailed(step: .uploadAndUnpack, exitCode: unpack.exitCode, summary: msg)
        }
        await onStepUpdate(.uploadAndUnpack, .passed)

        // Step 2: Read-only compatibility check
        await onStepUpdate(.compatCheck, .running)
        let compatResult = try await client.execute(CarPlayCommands.compatCheck, onOutput: onLog)
        let compatReport = CompatParser.parse(compatResult.combinedOutput)
        if compatReport.isBlocked {
            let summary = compatReport.blocks.joined(separator: "; ")
            await onStepUpdate(.compatCheck, .failed(summary))
            throw CarPlayInstallerError.compatBlocked(compatReport.blocks)
        }
        guard compatResult.succeeded else {
            let msg = compatResult.combinedOutput.trimmingCharacters(in: .whitespacesAndNewlines)
            await onStepUpdate(.compatCheck, .failed(msg))
            throw CarPlayInstallerError.stepFailed(step: .compatCheck, exitCode: compatResult.exitCode, summary: msg)
        }
        if !compatReport.warnings.isEmpty {
            await onStepUpdate(.compatCheck, .warning("\(compatReport.warnings.count) warning(s)"))
        } else {
            await onStepUpdate(.compatCheck, .passed)
        }

        // Step 3: Read-only dry-run
        await onStepUpdate(.dryRun, .running)
        let dryRun = try await client.execute(CarPlayCommands.installDryRun, onOutput: onLog)
        guard dryRun.succeeded else {
            let msg = dryRun.combinedOutput.trimmingCharacters(in: .whitespacesAndNewlines)
            await onStepUpdate(.dryRun, .failed(msg))
            throw CarPlayInstallerError.stepFailed(step: .dryRun, exitCode: dryRun.exitCode, summary: msg)
        }
        await onStepUpdate(.dryRun, .passed)

        // Step 4: Safe-mode install (mutating -> requires user confirmation)
        let installApproved = await confirm(
            StepConfirmationRequest(
                title: "Install EntryNav2-CarPlay?",
                message: "This writes CarPlay files to the head unit in safe mode and creates a byte-for-byte backup in /var/local/data/CarPlay/.install-backup/.",
                commandPreview: CarPlayCommands.installSafe
            )
        )
        guard installApproved else {
            await onStepUpdate(.safeInstall, .cancelled)
            throw CarPlayInstallerError.userCancelled(.safeInstall)
        }

        await onStepUpdate(.safeInstall, .running)
        let installResult = try await client.execute(CarPlayCommands.installSafe, onOutput: onLog)
        guard installResult.succeeded else {
            let msg = installResult.combinedOutput.trimmingCharacters(in: .whitespacesAndNewlines)
            await onStepUpdate(.safeInstall, .failed(msg))
            throw CarPlayInstallerError.stepFailed(step: .safeInstall, exitCode: installResult.exitCode, summary: msg)
        }
        await onStepUpdate(.safeInstall, .passed)

        // Step 5: Reboot (mutating -> requires user confirmation)
        let rebootApproved = await confirm(
            StepConfirmationRequest(
                title: "Reboot head unit now?",
                message: "A full reboot (~3 minutes) is required to load the iDrive HMI plugin. An ignition cycle alone is not enough.",
                commandPreview: CarPlayCommands.reboot
            )
        )
        guard rebootApproved else {
            await onStepUpdate(.reboot, .cancelled)
            return compatReport
        }

        await onStepUpdate(.reboot, .running)
        do {
            let rebootResult = try await client.execute(CarPlayCommands.reboot, onOutput: onLog)
            guard rebootResult.succeeded else {
                let msg = rebootResult.combinedOutput.trimmingCharacters(in: .whitespacesAndNewlines)
                await onStepUpdate(.reboot, .failed(msg))
                throw CarPlayInstallerError.stepFailed(step: .reboot, exitCode: rebootResult.exitCode, summary: msg)
            }
            await onStepUpdate(.reboot, .passed)
        } catch SSHTransportError.connectionClosed {
            // Expected when `systemctl reboot` drops the SSH daemon mid-command.
            await onLog("Head unit closed SSH connection while rebooting.")
            await onStepUpdate(.reboot, .passed)
        }

        return compatReport
    }

    public func setKillSwitch(
        enabled: Bool,
        confirm: @escaping ConfirmHandler,
        onLog: @escaping LogHandler
    ) async throws {
        let cmd = enabled ? CarPlayCommands.enableKillSwitch : CarPlayCommands.disableKillSwitch
        let approved = await confirm(
            StepConfirmationRequest(
                title: enabled ? "Enable Kill Switch?" : "Disable Kill Switch?",
                message: enabled
                    ? "Creates /var/local/data/CarPlay/killswitch to immediately prevent carplayd from starting without remounting /."
                    : "Removes the kill switch files so carplayd can start again.",
                commandPreview: cmd
            )
        )
        guard approved else {
            throw CarPlayInstallerError.userCancelled(.safeInstall)
        }
        let result = try await client.execute(cmd, onOutput: onLog)
        guard result.succeeded else {
            throw CarPlayInstallerError.stepFailed(
                step: .safeInstall,
                exitCode: result.exitCode,
                summary: result.combinedOutput
            )
        }
    }

    public func isKillSwitchActive() async throws -> Bool {
        let result = try await client.execute(CarPlayCommands.checkKillSwitchStatus)
        return result.stdout.trimmingCharacters(in: .whitespacesAndNewlines) == "ACTIVE"
    }

    public func runUninstall(
        keepData: Bool,
        confirm: @escaping ConfirmHandler,
        onLog: @escaping LogHandler
    ) async throws {
        let dryRun = try await client.execute(CarPlayCommands.uninstallDryRun(keepData: keepData), onOutput: onLog)
        guard dryRun.succeeded else {
            throw CarPlayInstallerError.stepFailed(
                step: .dryRun,
                exitCode: dryRun.exitCode,
                summary: dryRun.combinedOutput
            )
        }
        let cmd = CarPlayCommands.uninstall(keepData: keepData)
        let approved = await confirm(
            StepConfirmationRequest(
                title: "Uninstall EntryNav2-CarPlay?",
                message: keepData
                    ? "Restores all modified system files byte-for-byte while keeping /var/local/data/CarPlay/."
                    : "Restores all modified system files byte-for-byte and removes /var/local/data/CarPlay/.",
                commandPreview: cmd
            )
        )
        guard approved else {
            throw CarPlayInstallerError.userCancelled(.safeInstall)
        }
        let result = try await client.execute(cmd, onOutput: onLog)
        guard result.succeeded else {
            throw CarPlayInstallerError.stepFailed(
                step: .safeInstall,
                exitCode: result.exitCode,
                summary: result.combinedOutput
            )
        }
    }
}
