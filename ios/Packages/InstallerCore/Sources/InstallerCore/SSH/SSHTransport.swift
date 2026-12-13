import Foundation

public struct SSHCommandResult: Equatable, Sendable {
    public let command: String
    public let exitCode: Int32
    public let stdout: String
    public let stderr: String

    public init(command: String, exitCode: Int32, stdout: String, stderr: String = "") {
        self.command = command
        self.exitCode = exitCode
        self.stdout = stdout
        self.stderr = stderr
    }

    public var combinedOutput: String {
        if stderr.isEmpty { return stdout }
        if stdout.isEmpty { return stderr }
        return stdout + (stdout.hasSuffix("\n") ? "" : "\n") + stderr
    }

    public var succeeded: Bool {
        exitCode == 0
    }
}

public enum SSHTransportError: Error, Equatable, LocalizedError, Sendable {
    case notConnected
    case authenticationFailed
    case hostKeyRejected
    case hostKeyMismatch(expected: String, actual: String)
    case connectionClosed
    case timeout
    case uploadFailed(String)
    case downloadFailed(String)
    case underlying(String)

    public var errorDescription: String? {
        switch self {
        case .notConnected:
            return "Not connected to the head unit."
        case .authenticationFailed:
            return "SSH authentication failed. Check the root password."
        case .hostKeyRejected:
            return "SSH host key was rejected."
        case .hostKeyMismatch(let expected, let actual):
            return "SSH host key changed! Expected \(expected), got \(actual). Connection refused."
        case .connectionClosed:
            return "SSH connection closed."
        case .timeout:
            return "SSH connection timed out."
        case .uploadFailed(let msg):
            return "File upload failed: \(msg)"
        case .downloadFailed(let msg):
            return "File download failed: \(msg)"
        case .underlying(let msg):
            return msg
        }
    }
}

public protocol SSHClientProtocol: Sendable {
    var isConnected: Bool { get async }
    func execute(
        _ command: String,
        onOutput: (@Sendable (String) async -> Void)?
    ) async throws -> SSHCommandResult
    func upload(data: Data, remotePath: String) async throws
    func download(remotePath: String) async throws -> Data
    func disconnect() async
}

public extension SSHClientProtocol {
    func execute(_ command: String) async throws -> SSHCommandResult {
        try await execute(command, onOutput: nil)
    }
}
