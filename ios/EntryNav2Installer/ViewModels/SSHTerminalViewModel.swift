import Foundation
import InstallerCore

@MainActor
final class SSHTerminalViewModel: ObservableObject {
    @Published var commandInput: String = ""
    @Published private(set) var outputLines: [String] = []
    @Published private(set) var isRunning: Bool = false
    @Published private(set) var history: [String] = []

    func runCommand(using client: any SSHClientProtocol) async {
        let cmd = commandInput.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !cmd.isEmpty else { return }

        commandInput = ""
        history.append(cmd)
        outputLines.append("$ \(cmd)")
        isRunning = true
        defer { isRunning = false }

        do {
            let result = try await client.execute(cmd) { [weak self] chunk in
                await MainActor.run {
                    self?.appendChunk(chunk)
                }
            }
            if !result.succeeded {
                outputLines.append("[exit \(result.exitCode)]")
            }
        } catch {
            outputLines.append("[error] \(error.localizedDescription)")
        }
    }

    func clear() {
        outputLines.removeAll()
    }

    private func appendChunk(_ text: String) {
        let lines = text.split(omittingEmptySubsequences: false, whereSeparator: \.isNewline)
        for line in lines where !line.isEmpty {
            outputLines.append(String(line))
        }
    }
}
