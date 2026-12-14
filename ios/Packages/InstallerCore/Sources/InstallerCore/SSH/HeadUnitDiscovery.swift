import Foundation

public struct DiscoveryCandidate: Equatable, Sendable {
    public let host: String
    public let port: Int
    public let source: String

    public init(host: String, port: Int = ConnectionConfig.defaultPort, source: String) {
        self.host = host
        self.port = port
        self.source = source
    }
}

public protocol PortProbing: Sendable {
    func isSSHOpen(host: String, port: Int, timeout: TimeInterval) async -> Bool
}

/// Discovers the BMW EntryNav2 head unit on the ENET link-local network.
/// Always checks the canonical `169.254.1.0` address first, then optional link-local candidates.
/// Never scans public, Wi-Fi, or cellular networks.
public struct HeadUnitDiscovery: Sendable {
    public static let canonicalHosts: [String] = [
        "169.254.1.0",
        "169.254.199.99",
        "169.254.199.98"
    ]

    private let prober: any PortProbing

    public init(prober: any PortProbing) {
        self.prober = prober
    }

    public static func filterLinkLocalHosts(_ hosts: [String]) -> [String] {
        var seen = Set<String>()
        var result: [String] = []
        for host in hosts {
            let trimmed = host.trimmingCharacters(in: .whitespacesAndNewlines)
            guard ConnectionConfig.isValidIPv4(trimmed),
                  trimmed.hasPrefix("169.254."),
                  seen.insert(trimmed).inserted else {
                continue
            }
            result.append(trimmed)
        }
        return result
    }

    public func discover(
        additionalCandidates: [String] = [],
        port: Int = ConnectionConfig.defaultPort,
        timeout: TimeInterval = 1.5
    ) async -> DiscoveryCandidate? {
        let ordered = Self.filterLinkLocalHosts(Self.canonicalHosts + additionalCandidates)
        for host in ordered {
            if await prober.isSSHOpen(host: host, port: port, timeout: timeout) {
                let source = host == ConnectionConfig.defaultHost ? "Default ENET IP" : "Link-local ENET probe"
                return DiscoveryCandidate(host: host, port: port, source: source)
            }
        }
        return nil
    }
}
