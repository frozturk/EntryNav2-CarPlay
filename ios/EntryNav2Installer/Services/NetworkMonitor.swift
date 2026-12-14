import Foundation
import InstallerCore
import Network

@MainActor
final class EthernetNetworkMonitor: ObservableObject {
    @Published private(set) var hasWiredEthernet: Bool = false
    @Published private(set) var statusDescription: String = "Checking network..."

    private var monitor: NWPathMonitor?
    private let queue = DispatchQueue(label: "io.github.oguzkarcan.entrynav2.netmon")

    func start() {
        stop()
        let newMonitor = NWPathMonitor()
        newMonitor.pathUpdateHandler = { [weak self] path in
            let wired = path.availableInterfaces.contains { $0.type == .wiredEthernet }
            let desc: String
            if wired {
                desc = "USB/Lightning Ethernet adapter detected"
            } else if path.status == .satisfied {
                desc = "No Ethernet adapter detected (connect ENET adapter)"
            } else {
                desc = "No active network interface"
            }
            Task { @MainActor in
                self?.hasWiredEthernet = wired
                self?.statusDescription = desc
            }
        }
        newMonitor.start(queue: queue)
        monitor = newMonitor
    }

    func stop() {
        monitor?.cancel()
        monitor = nil
    }
}

/// Probes TCP port 22 on link-local ENET hosts using Network.framework.
struct NWPortProber: PortProbing {
    func isSSHOpen(host: String, port: Int, timeout: TimeInterval) async -> Bool {
        guard let validPort = UInt16(exactly: port),
              let nwPort = NWEndpoint.Port(rawValue: validPort) else {
            return false
        }
        let params = NWParameters.tcp
        params.requiredInterfaceType = .wiredEthernet

        return await withCheckedContinuation { continuation in
            let conn = NWConnection(host: NWEndpoint.Host(host), port: nwPort, using: params)
            let gate = ResumeGate()
            let queue = DispatchQueue(label: "io.github.oguzkarcan.entrynav2.probe.\(host)")

            conn.stateUpdateHandler = { state in
                switch state {
                case .ready:
                    if gate.tryResume() {
                        conn.cancel()
                        continuation.resume(returning: true)
                    }
                case .failed, .cancelled:
                    if gate.tryResume() {
                        conn.cancel()
                        continuation.resume(returning: false)
                    }
                default:
                    break
                }
            }

            conn.start(queue: queue)
            queue.asyncAfter(deadline: .now() + timeout) {
                if gate.tryResume() {
                    conn.cancel()
                    continuation.resume(returning: false)
                }
            }
        }
    }
}

private final class ResumeGate: @unchecked Sendable {
    private let lock = NSLock()
    private var resumed = false

    func tryResume() -> Bool {
        lock.lock()
        defer { lock.unlock() }
        if resumed { return false }
        resumed = true
        return true
    }
}
