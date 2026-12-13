import Foundation
import Testing
@testable import InstallerCore

actor FakeSSHClient: SSHClientProtocol {
    var isConnected: Bool = true
    var executedCommands: [String] = []
    var uploadedFiles: [String: Data] = [:]
    var remoteFiles: [String: Data] = [:]
    var commandHandlers: [String: @Sendable () throws -> SSHCommandResult] = [:]

    func setHandler(for command: String, handler: @escaping @Sendable () throws -> SSHCommandResult) {
        commandHandlers[command] = handler
    }

    func execute(
        _ command: String,
        onOutput: (@Sendable (String) async -> Void)?
    ) async throws -> SSHCommandResult {
        executedCommands.append(command)
        let result: SSHCommandResult
        if let handler = commandHandlers[command] {
            result = try handler()
        } else {
            result = SSHCommandResult(command: command, exitCode: 0, stdout: "OK\n")
        }
        if let onOutput, !result.combinedOutput.isEmpty {
            await onOutput(result.combinedOutput)
        }
        return result
    }

    func upload(data: Data, remotePath: String) async throws {
        uploadedFiles[remotePath] = data
    }

    func download(remotePath: String) async throws -> Data {
        guard let data = remoteFiles[remotePath] else {
            throw SSHTransportError.downloadFailed("Not found: \(remotePath)")
        }
        return data
    }

    func disconnect() async {
        isConnected = false
    }
}

@Suite("CarPlay Installer Pipeline")
struct CarPlayInstallerTests {
    @Test func fullInstallPipelineHappyPathWithRebootDisconnect() async throws {
        let client = FakeSSHClient()
        await client.setHandler(for: CarPlayCommands.compatCheck) {
            SSHCommandResult(
                command: CarPlayCommands.compatCheck,
                exitCode: 0,
                stdout: "[@ok] wayland-0 present\n[@ok] mfi /dev/i2c-0\n"
            )
        }
        await client.setHandler(for: CarPlayCommands.reboot) {
            throw SSHTransportError.connectionClosed
        }

        let installer = CarPlayInstaller(client: client)
        let logBuffer = OutputLogBuffer()
        let report = try await installer.runInstallPipeline(
            archiveData: Data([1, 2, 3, 4]),
            confirm: { _ in true },
            onStepUpdate: { _, _ in },
            onLog: { line in await logBuffer.append(line) }
        )

        #expect(!report.isBlocked)
        #expect(report.oks.count == 2)
        let cmds = await client.executedCommands
        #expect(cmds == [
            CarPlayCommands.unpackStage,
            CarPlayCommands.compatCheck,
            CarPlayCommands.installDryRun,
            CarPlayCommands.installSafe,
            CarPlayCommands.reboot
        ])
        let uploaded = await client.uploadedFiles[CarPlayCommands.remoteArchivePath]
        #expect(uploaded == Data([1, 2, 3, 4]))
    }

    @Test func compatBlockAbortsBeforeDryRunAndInstall() async {
        let client = FakeSSHClient()
        await client.setHandler(for: CarPlayCommands.compatCheck) {
            SSHCommandResult(
                command: CarPlayCommands.compatCheck,
                exitCode: 0,
                stdout: "[@ok] wayland\n[@block] incompatible HMI version\n"
            )
        }

        let installer = CarPlayInstaller(client: client)
        do {
            _ = try await installer.runInstallPipeline(
                archiveData: Data([9]),
                confirm: { _ in true },
                onStepUpdate: { _, _ in },
                onLog: { _ in }
            )
            Issue.record("Expected compatBlocked error")
        } catch let error as CarPlayInstallerError {
            guard case .compatBlocked(let blocks) = error else {
                Issue.record("Unexpected error: \(error)")
                return
            }
            #expect(blocks.count == 1)
        } catch {
            Issue.record("Unexpected error: \(error)")
        }

        let cmds = await client.executedCommands
        #expect(cmds == [CarPlayCommands.unpackStage, CarPlayCommands.compatCheck])
    }

    @Test func userDecliningSafeInstallStopsBeforeWriting() async {
        let client = FakeSSHClient()
        let installer = CarPlayInstaller(client: client)

        do {
            _ = try await installer.runInstallPipeline(
                archiveData: Data([9]),
                confirm: { _ in false },
                onStepUpdate: { _, _ in },
                onLog: { _ in }
            )
            Issue.record("Expected userCancelled")
        } catch let error as CarPlayInstallerError {
            #expect(error == .userCancelled(.safeInstall))
        } catch {
            Issue.record("Unexpected error: \(error)")
        }

        let cmds = await client.executedCommands
        #expect(!cmds.contains(CarPlayCommands.installSafe))
        #expect(!cmds.contains(CarPlayCommands.reboot))
    }

    @Test func rebootExplicitNonZeroFailureIsNotMasked() async {
        let client = FakeSSHClient()
        await client.setHandler(for: CarPlayCommands.reboot) {
            SSHCommandResult(command: CarPlayCommands.reboot, exitCode: 1, stdout: "", stderr: "Failed to reboot")
        }

        let installer = CarPlayInstaller(client: client)
        do {
            _ = try await installer.runInstallPipeline(
                archiveData: Data([9]),
                confirm: { _ in true },
                onStepUpdate: { _, _ in },
                onLog: { _ in }
            )
            Issue.record("Expected stepFailed for reboot")
        } catch let error as CarPlayInstallerError {
            guard case .stepFailed(let step, let exitCode, _) = error else {
                Issue.record("Unexpected error: \(error)")
                return
            }
            #expect(step == .reboot)
            #expect(exitCode == 1)
        } catch {
            Issue.record("Unexpected error: \(error)")
        }
    }

    @Test func killSwitchAndUninstallCommands() async throws {
        let client = FakeSSHClient()
        let installer = CarPlayInstaller(client: client)

        try await installer.setKillSwitch(enabled: true, confirm: { _ in true }, onLog: { _ in })
        try await installer.runUninstall(keepData: true, confirm: { _ in true }, onLog: { _ in })

        let cmds = await client.executedCommands
        #expect(cmds == [
            CarPlayCommands.enableKillSwitch,
            CarPlayCommands.uninstallDryRun(keepData: true),
            CarPlayCommands.uninstall(keepData: true)
        ])
    }
}
