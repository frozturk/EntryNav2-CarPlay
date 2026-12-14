import Foundation

public struct ConnectionConfig: Equatable, Sendable, Codable {
    public static let defaultHost = "169.254.1.0"
    public static let defaultPort = 22
    public static let defaultUsername = "root"

    public var host: String
    public var port: Int
    public var username: String

    public init(
        host: String = ConnectionConfig.defaultHost,
        port: Int = ConnectionConfig.defaultPort,
        username: String = ConnectionConfig.defaultUsername
    ) {
        self.host = host.trimmingCharacters(in: .whitespacesAndNewlines)
        self.port = port
        self.username = username.trimmingCharacters(in: .whitespacesAndNewlines)
    }

    public enum ValidationError: Error, Equatable, LocalizedError, Sendable {
        case emptyHost
        case invalidHost(String)
        case invalidPort(Int)
        case emptyUsername
        case invalidUsername(String)

        public var errorDescription: String? {
            switch self {
            case .emptyHost:
                return "Host address cannot be empty."
            case .invalidHost(let h):
                return "Invalid IPv4 host address: \(h)"
            case .invalidPort(let p):
                return "Port must be between 1 and 65535 (got \(p))."
            case .emptyUsername:
                return "Username cannot be empty."
            case .invalidUsername(let u):
                return "Username contains unsupported characters: \(u)"
            }
        }
    }

    public func validate() throws {
        guard !host.isEmpty else { throw ValidationError.emptyHost }
        guard Self.isValidIPv4(host) else { throw ValidationError.invalidHost(host) }
        guard (1...65535).contains(port) else { throw ValidationError.invalidPort(port) }
        guard !username.isEmpty else { throw ValidationError.emptyUsername }
        let allowed = CharacterSet.alphanumerics.union(CharacterSet(charactersIn: "._-"))
        guard username.unicodeScalars.allSatisfy({ allowed.contains($0) }) else {
            throw ValidationError.invalidUsername(username)
        }
    }

    public var isLinkLocal: Bool {
        host.hasPrefix("169.254.")
    }

    public static func isValidIPv4(_ address: String) -> Bool {
        let parts = address.split(separator: ".", omittingEmptySubsequences: false)
        guard parts.count == 4 else { return false }
        for part in parts {
            guard !part.isEmpty, part.count <= 3,
                  part.allSatisfy(\.isASCII),
                  part.allSatisfy(\.isNumber),
                  let value = Int(part),
                  (0...255).contains(value) else {
                return false
            }
            if part.count > 1 && part.first == "0" {
                return false
            }
        }
        return true
    }
}
