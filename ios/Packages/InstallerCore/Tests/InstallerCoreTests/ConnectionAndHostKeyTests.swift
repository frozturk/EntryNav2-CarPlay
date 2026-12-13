import Foundation
import Testing
@testable import InstallerCore

@Suite("Connection and Host Key")
struct ConnectionAndHostKeyTests {
    @Test func defaultConnectionConfigIsValid() throws {
        let cfg = ConnectionConfig()
        #expect(cfg.host == "169.254.1.0")
        #expect(cfg.port == 22)
        #expect(cfg.username == "root")
        #expect(cfg.isLinkLocal)
        try cfg.validate()
    }

    @Test func invalidHostsAndPortsAreRejected() {
        #expect(throws: Error.self) { try ConnectionConfig(host: "").validate() }
        #expect(throws: Error.self) { try ConnectionConfig(host: "169.254.1.999").validate() }
        #expect(throws: Error.self) { try ConnectionConfig(host: "169.254.01.0").validate() }
        #expect(throws: Error.self) { try ConnectionConfig(host: "evil.com; rm -rf /").validate() }
        #expect(throws: Error.self) { try ConnectionConfig(port: 0).validate() }
        #expect(throws: Error.self) { try ConnectionConfig(port: 70000).validate() }
        #expect(throws: Error.self) { try ConnectionConfig(username: "root;id").validate() }
    }

    @Test func tofuHostKeyPinningAcceptsThenDetectsMismatch() async throws {
        let store = InMemoryHostKeyStore()
        let verifier = TOFUHostKeyVerifier(store: store)

        let first = await verifier.verify(
            host: "169.254.1.0",
            port: 22,
            algorithm: "ssh-ed25519",
            sha256Fingerprint: "SHA256:abc123"
        )
        guard case .unknownHost(let record) = first else {
            Issue.record("Expected .unknownHost, got \(first)")
            return
        }

        try await verifier.trust(record)

        let second = await verifier.verify(
            host: "169.254.1.0",
            port: 22,
            algorithm: "ssh-ed25519",
            sha256Fingerprint: "SHA256:abc123"
        )
        #expect(second == .trusted)

        let tampered = await verifier.verify(
            host: "169.254.1.0",
            port: 22,
            algorithm: "ssh-ed25519",
            sha256Fingerprint: "SHA256:DIFFERENT"
        )
        guard case .mismatch(let expected, let actual) = tampered else {
            Issue.record("Expected .mismatch, got \(tampered)")
            return
        }
        #expect(expected.sha256Fingerprint == "SHA256:abc123")
        #expect(actual.sha256Fingerprint == "SHA256:DIFFERENT")
    }

    @Test func discoveryFiltersOutNonLinkLocalHosts() async {
        struct MockProber: PortProbing {
            let openHosts: Set<String>
            func isSSHOpen(host: String, port: Int, timeout: TimeInterval) async -> Bool {
                openHosts.contains(host)
            }
        }

        let filtered = HeadUnitDiscovery.filterLinkLocalHosts([
            "192.168.1.1",
            "10.0.0.1",
            "169.254.1.0",
            "169.254.42.10",
            "169.254.1.0",
            "not-an-ip"
        ])
        #expect(filtered == ["169.254.1.0", "169.254.42.10"])

        let discovery = HeadUnitDiscovery(prober: MockProber(openHosts: ["192.168.1.1", "169.254.42.10"]))
        let found = await discovery.discover(additionalCandidates: ["192.168.1.1", "169.254.42.10"])
        #expect(found?.host == "169.254.42.10")
    }
}
