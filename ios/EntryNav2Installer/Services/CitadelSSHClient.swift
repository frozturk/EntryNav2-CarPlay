import Citadel
import CryptoKit
import Foundation
import InstallerCore
import NIO
import NIOSSH

/// Production SSH client backed by Citadel (`swift-nio-ssh`).
/// Enforces TOFU host-key pinning via `TOFUHostKeyVerifier` before completing any connection.
actor CitadelSSHClient: SSHClientProtocol {
    typealias HostKeyApprovalHandler = @Sendable (HostKeyRecord) async -> Bool

    private var client: SSHClient?
    private let hostKeyVerifier: TOFUHostKeyVerifier

    init(hostKeyStore: any HostKeyStore) {
        self.hostKeyVerifier = TOFUHostKeyVerifier(store: hostKeyStore)
    }

    var isConnected: Bool {
        client != nil
    }

    func connect(
        config: ConnectionConfig,
        password: String,
        onUnknownHostKey: @escaping HostKeyApprovalHandler
    ) async throws {
        try config.validate()
        await disconnect()

        let validator = TOFUNIOHostKeyValidator(
            host: config.host,
            port: config.port,
            verifier: hostKeyVerifier,
            onUnknownHostKey: onUnknownHostKey
        )

        let settings = SSHClientSettings(
            host: config.host,
            port: config.port,
            authenticationMethod: { .passwordBased(username: config.username, password: password) },
            hostKeyValidator: .custom(validator)
        )

        do {
            self.client = try await SSHClient.connect(to: settings)
        } catch let err as SSHTransportError {
            throw err
        } catch {
            throw SSHTransportError.underlying(error.localizedDescription)
        }
    }

    func execute(
        _ command: String,
        onOutput: (@Sendable (String) async -> Void)?
    ) async throws -> SSHCommandResult {
        guard let client else { throw SSHTransportError.notConnected }

        do {
            let streams = try await client.executeCommandStream(command)
            var stdout = ""
            var stderr = ""

            for try await chunk in streams {
                switch chunk {
                case .stdout(let buffer):
                    let str = String(buffer: buffer)
                    stdout += str
                    if let onOutput { await onOutput(str) }
                case .stderr(let buffer):
                    let str = String(buffer: buffer)
                    stderr += str
                    if let onOutput { await onOutput(str) }
                }
            }
            return SSHCommandResult(command: command, exitCode: 0, stdout: stdout, stderr: stderr)
        } catch let exitErr as SSHClient.CommandFailed {
            return SSHCommandResult(command: command, exitCode: Int32(exitErr.exitCode), stdout: "", stderr: exitErr.localizedDescription)
        } catch {
            let desc = error.localizedDescription.lowercased()
            if desc.contains("closed") || desc.contains("eof") || desc.contains("reset") {
                throw SSHTransportError.connectionClosed
            }
            throw SSHTransportError.underlying(error.localizedDescription)
        }
    }

    func upload(data: Data, remotePath: String) async throws {
        guard let client else { throw SSHTransportError.notConnected }
        do {
            let sftp = try await client.openSFTP()
            try await sftp.withFile(filePath: remotePath, flags: [.write, .create, .truncate]) { file in
                var buffer = ByteBufferAllocator().buffer(capacity: data.count)
                buffer.writeBytes(data)
                try await file.write(buffer)
            }
            try? await sftp.close()
        } catch {
            // Fallback: base64 stream over SSH exec if SFTP subsystem is unavailable on older head units
            let b64 = data.base64EncodedString()
            let escapedPath = remotePath.replacingOccurrences(of: "'", with: "'\\''")
            let cmd = "printf '%s' '\(b64)' | base64 -d > '\(escapedPath)'"
            let res = try await execute(cmd, onOutput: nil)
            guard res.succeeded else {
                throw SSHTransportError.uploadFailed(res.combinedOutput)
            }
        }
    }

    func download(remotePath: String) async throws -> Data {
        guard let client else { throw SSHTransportError.notConnected }
        do {
            let sftp = try await client.openSFTP()
            let buffer = try await sftp.withFile(filePath: remotePath, flags: .read) { file in
                try await file.readAll()
            }
            try? await sftp.close()
            return Data(buffer: buffer)
        } catch {
            let escapedPath = remotePath.replacingOccurrences(of: "'", with: "'\\''")
            let res = try await execute("base64 '\(escapedPath)'", onOutput: nil)
            guard res.succeeded,
                  let decoded = Data(base64Encoded: res.stdout, options: .ignoreUnknownCharacters) else {
                throw SSHTransportError.downloadFailed(res.combinedOutput)
            }
            return decoded
        }
    }

    func disconnect() async {
        if let client {
            try? await client.close()
            self.client = nil
        }
    }
}

private final class TOFUNIOHostKeyValidator: NIOSSHClientServerAuthenticationDelegate, @unchecked Sendable {
    private let host: String
    private let port: Int
    private let verifier: TOFUHostKeyVerifier
    private let onUnknownHostKey: CitadelSSHClient.HostKeyApprovalHandler

    init(
        host: String,
        port: Int,
        verifier: TOFUHostKeyVerifier,
        onUnknownHostKey: @escaping CitadelSSHClient.HostKeyApprovalHandler
    ) {
        self.host = host
        self.port = port
        self.verifier = verifier
        self.onUnknownHostKey = onUnknownHostKey
    }

    func validateHostKey(hostKey: NIOSSHPublicKey, validationCompletePromise: EventLoopPromise<Void>) {
        var buffer = ByteBufferAllocator().buffer(capacity: 256)
        _ = hostKey.write(to: &buffer)
        let keyBytes = Data(buffer: buffer)
        let digest = SHA256.hash(data: keyBytes)
        let fingerprint = "SHA256:" + Data(digest).base64EncodedString()
        let algorithm = String(describing: type(of: hostKey))

        Task {
            let result = await verifier.verify(
                host: host,
                port: port,
                algorithm: algorithm,
                sha256Fingerprint: fingerprint
            )
            switch result {
            case .trusted:
                validationCompletePromise.succeed(())
            case .unknownHost(let record):
                let approved = await onUnknownHostKey(record)
                if approved {
                    do {
                        try await verifier.trust(record)
                        validationCompletePromise.succeed(())
                    } catch {
                        validationCompletePromise.fail(error)
                    }
                } else {
                    validationCompletePromise.fail(SSHTransportError.hostKeyRejected)
                }
            case .mismatch(let expected, let actual):
                validationCompletePromise.fail(
                    SSHTransportError.hostKeyMismatch(
                        expected: expected.sha256Fingerprint,
                        actual: actual.sha256Fingerprint
                    )
                )
            }
        }
    }
}
