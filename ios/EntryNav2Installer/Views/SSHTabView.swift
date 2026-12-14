import SwiftUI

struct SSHTabView: View {
    @EnvironmentObject private var installerVM: InstallerViewModel
    @StateObject private var terminalVM = SSHTerminalViewModel()

    var body: some View {
        NavigationStack {
            VStack(spacing: 0) {
                if !installerVM.isConnected {
                    ContentUnavailableView(
                        "Not Connected",
                        systemImage: "terminal",
                        description: Text("Connect to your EntryNav2 head unit on the CarPlay tab first.")
                    )
                } else {
                    ScrollViewReader { proxy in
                        ScrollView {
                            LazyVStack(alignment: .leading, spacing: 4) {
                                ForEach(Array(terminalVM.outputLines.enumerated()), id: \.offset) { idx, line in
                                    Text(line)
                                        .font(.system(.caption, design: .monospaced))
                                        .foregroundStyle(line.hasPrefix("$ ") ? .green : .primary)
                                        .textSelection(.enabled)
                                        .id(idx)
                                }
                            }
                            .frame(maxWidth: .infinity, alignment: .leading)
                            .padding(12)
                        }
                        .background(Color(.secondarySystemBackground))
                        .onChange(of: terminalVM.outputLines.count) { _, newCount in
                            if newCount > 0 {
                                proxy.scrollTo(newCount - 1, anchor: .bottom)
                            }
                        }
                    }

                    Divider()

                    HStack(spacing: 8) {
                        TextField("Enter shell command...", text: $terminalVM.commandInput)
                            .font(.system(.body, design: .monospaced))
                            .textInputAutocapitalization(.never)
                            .autocorrectionDisabled()
                            .submitLabel(.send)
                            .onSubmit {
                                guard !installerVM.isBusy else { return }
                                Task { await terminalVM.runCommand(using: installerVM.sshClient) }
                            }

                        Button {
                            Task { await terminalVM.runCommand(using: installerVM.sshClient) }
                        } label: {
                            Image(systemName: "arrow.up.circle.fill")
                                .font(.title2)
                        }
                        .disabled(installerVM.isBusy || terminalVM.isRunning || terminalVM.commandInput.trimmingCharacters(in: .whitespaces).isEmpty)
                    }
                    .padding(12)
                }
            }
            .navigationTitle("SSH Terminal")
            .toolbar {
                ToolbarItem(placement: .topBarTrailing) {
                    Button("Clear") {
                        terminalVM.clear()
                    }
                    .disabled(terminalVM.outputLines.isEmpty)
                }
            }
        }
    }
}
