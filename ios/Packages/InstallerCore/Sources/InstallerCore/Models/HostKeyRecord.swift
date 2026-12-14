import Foundation

public struct HostKeyRecord: Equatable, Sendable, Codable {
    public let host: String
    public let port: Int
    public let algorithm: String
    public let sha256Fingerprint: String
    public let firstSeenAt: Date

    public init(
        host: String,
        port: Int,
        algorithm: String,
        sha256Fingerprint: String,
        firstSeenAt: Date = Date()
    ) {
        self.host = host
        self.port = port
        self.algorithm = algorithm
        self.sha256Fingerprint = sha256Fingerprint
        self.firstSeenAt = firstSeenAt
    }

    public var keyIdentifier: String {
        "\(host):\(port)"
    }
}

public enum HostKeyVerificationResult: Equatable, Sendable {
    case trusted
    case unknownHost(HostKeyRecord)
    case mismatch(expected: HostKeyRecord, actual: HostKeyRecord)
}

public protocol HostKeyStore: Sendable {
    func record(for host: String, port: Int) async -> HostKeyRecord?
    func save(_ record: HostKeyRecord) async throws
    func remove(host: String, port: Int) async throws
}

public actor InMemoryHostKeyStore: HostKeyStore {
    private var records: [String: HostKeyRecord] = [:]

    public init(initial: [HostKeyRecord] = []) {
        for r in initial {
            records[r.keyIdentifier] = r
        }
    }

    public func record(for host: String, port: Int) -> HostKeyRecord? {
        records["\(host):\(port)"]
    }

    public func save(_ record: HostKeyRecord) throws {
        records[record.keyIdentifier] = record
    }

    public func remove(host: String, port: Int) throws {
        records.removeValue(forKey: "\(host):\(port)")
    }
}

public struct TOFUHostKeyVerifier: Sendable {
    private let store: any HostKeyStore

    public init(store: any HostKeyStore) {
        self.store = store
    }

    public func verify(
        host: String,
        port: Int,
        algorithm: String,
        sha256Fingerprint: String
    ) async -> HostKeyVerificationResult {
        let candidate = HostKeyRecord(
            host: host,
            port: port,
            algorithm: algorithm,
            sha256Fingerprint: sha256Fingerprint
        )
        guard let existing = await store.record(for: host, port: port) else {
            return .unknownHost(candidate)
        }
        if existing.sha256Fingerprint == candidate.sha256Fingerprint &&
            existing.algorithm == candidate.algorithm {
            return .trusted
        }
        return .mismatch(expected: existing, actual: candidate)
    }

    public func trust(_ record: HostKeyRecord) async throws {
        try await store.save(record)
    }
}
