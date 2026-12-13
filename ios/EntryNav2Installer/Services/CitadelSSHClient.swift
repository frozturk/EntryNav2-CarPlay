import Citadel
import CryptoKit
import Foundation
import InstallerCore
import NIO
import NIOSSH

/// Production SSH client backed by Citadel (`swift-nio-ssh`).
/// Enforces TOFU host-key pinning via `TOFUHostKeyVerifier` without being raced by Citadel's
/// 10-second handshake timeout: an unknown host key fails the initial probe cleanly, prompts
/// the user without timeout pressure, and reconnects once pinned.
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

        do {
            try await attemptConnect(config: config, password: password)
        } catch let probe as UnknownHostKeyProbeError {
            let approved = await onUnknownHostKey(probe.record)
            guard approved else {
                throw SSHTransportError.hostKeyRejected
            }
            try await hostKeyVerifier.trust(probe.record)
            try await attemptConnect(config: config, password: password)
        }
    }

    private func attemptConnect(config: ConnectionConfig, password: String) async throws {
        let validator = TOFUNIOHostKeyValidator(
            host: config.host,
            port: config.port,
            verifier: hostKeyVerifier
        )

        var settings = SSHClientSettings(
            host: config.host,
            port: config.port,
            authenticationMethod: { .passwordBased(username: config.username, password: password) },
            hostKeyValidator: .custom(validator)
        )
        // EntryNav2 runs older Debian 7 / 2014-era SSH servers that commonly require
        // ssh-rsa, diffie-hellman-group14-sha1/sha256, or aes128-ctr.
        settings.algorithms = .all

        do {
            self.client = try await SSHClient.connect(to: settings)
        } catch let probe as UnknownHostKeyProbeError {
            throw probe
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

        var stdout = ""
        var stderr = ""

        do {
            let streams = try await client.executeCommandStream(command)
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
            // Preserve all streamed stdout/stderr emitted before the non-zero exit status.
            return SSHCommandResult(
                command: command,
                exitCode: Int32(exitErr.exitCode),
                stdout: stdout,
                stderr: stderr.isEmpty ? exitErr.localizedDescription : stderr
            )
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
            do {
                try await sftp.withFile(filePath: remotePath, flags: [.write, .create, .truncate]) { file in
                    var buffer = ByteBufferAllocator().buffer(capacity: data.count)
                    buffer.writeBytes(data)
                    try await file.write(buffer)
                }
                try? await sftp.close()
            } catch {
                try? await sftp.close()
                throw error
            }
        } catch {
            // Chunked base64 fallback (<= 24 KiB raw -> <= 32 KiB base64 per exec) to stay well
            // below Linux MAX_ARG_STRLEN (128 KiB) and SSH channel packet limits on older head units.
            try await uploadChunkedBase64(data: data, remotePath: remotePath)
        }
    }

    private func uploadChunkedBase64(data: Data, remotePath: String) async throws {
        let escapedPath = remotePath.replacingOccurrences(of: "'", with: "'\\''")
        let tmpPath = "\(escapedPath).b64.tmp"

        let initRes = try await execute(": > '\(tmpPath)'", onOutput: nil)
        guard initRes.succeeded else {
            throw SSHTransportError.uploadFailed(initRes.combinedOutput)
        }

        let chunkSize = 24 * 1024
        var offset = 0
        while offset < data.count {
            let end = min(offset + chunkSize, data.count)
            let chunk = data.subdata(in: offset..<end)
            let b64 = chunk.base64EncodedString()
            let res = try await execute("printf '%s' '\(b64)' >> '\(tmpPath)'", onOutput: nil)
            guard res.succeeded else {
                _ = try? await execute("rm -f '\(tmpPath)'", onOutput: nil)
                throw SSHTransportError.uploadFailed(res.combinedOutput)
            }
            offset = end
        }

        let decodeRes = try await execute("base64 -d '\(tmpPath)' > '\(escapedPath)' && rm -f '\(tmpPath)'", onOutput: nil)
        guard decodeRes.succeeded else {
            _ = try? await execute("rm -f '\(tmpPath)'", onOutput: nil)
            throw SSHTransportError.uploadFailed(decodeRes.combinedOutput)
        }
    }

    func download(remotePath: String) async throws -> Data {
        guard let client else { throw SSHTransportError.notConnected }
        do {
            let sftp = try await client.openSFTP()
            do {
                let buffer = try await sftp.withFile(filePath: remotePath, flags: .read) { file in
                    try await file.readAll()
                }
                try? await sftp.close()
                return Data(buffer: buffer)
            } catch {
                try? await sftp.close()
                throw error
            }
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

private struct UnknownHostKeyProbeError: Error, Sendable {
    let record: HostKeyRecord
}

private final class TOFUNIOHostKeyValidator: NIOSSHClientServerAuthenticationDelegate, @unchecked Sendable {
    private let host: String
    private let port: Int
    private let verifier: TOFUHostKeyVerifier

    init(host: String, port: Int, verifier: TOFUHostKeyVerifier) {
        self.host = host
        self.port = port
        self.verifier = verifier
    }

    func validateHostKey(hostKey: NIOSSHPublicKey, validationCompletePromise: EventLoopPromise<Void>) {
        var buffer = ByteBufferAllocator().buffer(capacity: 256)
        _ = hostKey.write(to: &buffer)
        let keyBytes = Data(buffer: buffer)
        let digest = SHA256.hash(data: keyBytes)
        // Strip '=' padding to match OpenSSH `ssh-keygen -lf` SHA256 fingerprint format.
        let fingerprint = "SHA256:" + Data(digest).base64EncodedString().trimmingCharacters(in: CharacterSet(charactersIn: "="))
        let algorithm = Self.parseSSHAlgorithmName(from: keyBytes) ?? "ssh-unknown"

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
                // Fail probe immediately so the user can review the fingerprint without hitting
                // Citadel's 10s handshake timeout; `connect()` will prompt and reconnect once trusted.
                validationCompletePromise.fail(UnknownHostKeyProbeError(record: record))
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

    /// Reads the leading SSH wire-format string (uint32 big-endian length + ASCII algorithm name).
    private static func parseSSHAlgorithmName(from wireBytes: Data) -> String? {
        guard wireBytes.count >= 4 else { return nil }
        let length = wireBytes.prefix(4).reduce(UInt32(0)) { ($0 << 8) | UInt32($1) }
        guard length > 0, length <= 64, wireBytes.count >= 4 + Int(length) else { return nil }
        let nameData = wireBytes.subdata(in: 4..<(4 + Int(length)))
        return String(data: nameData, encoding: .utf8)
    }
}
