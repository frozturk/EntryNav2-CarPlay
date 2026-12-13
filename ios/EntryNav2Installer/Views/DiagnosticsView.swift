import InstallerCore
import SwiftUI

struct DiagnosticsView: View {
    @EnvironmentObject private var installerVM: InstallerViewModel
    @Environment(\.dismiss) private var dismiss

    @State private var reportMarkdown: String = ""
    @State private var isCollecting = false
    @State private var errorMessage: String?

    var body: some View {
        NavigationStack {
            VStack(spacing: 12) {
                if isCollecting {
                    ProgressView("Collecting & redacting logs from head unit...")
                        .padding()
                } else if let error = errorMessage {
                    Text(error)
                        .foregroundStyle(.red)
                        .padding()
                } else if reportMarkdown.isEmpty {
                    ContentUnavailableView(
                        "Redacted Diagnostic Report",
                        systemImage: "shield.lefthalf.filled",
                        description: Text("Pulls /etc/version, carplay.conf, app.log, and entry-carplay-service.log and redacts VINs, MACs, IPv6 link-local addresses, Wi-Fi credentials, UDIDs, and non-169.254 IPs.")
                    )
                } else {
                    ScrollView {
                        Text(reportMarkdown)
                            .font(.caption2.monospaced())
                            .textSelection(.enabled)
                            .frame(maxWidth: .infinity, alignment: .leading)
                            .padding()
                    }
                }

                HStack {
                    Button {
                        Task { await collectReport() }
                    } label: {
                        Label("Collect Redacted Report", systemImage: "arrow.clockwise")
                    }
                    .buttonStyle(.borderedProminent)
                    .disabled(isCollecting)

                    if !reportMarkdown.isEmpty {
                        ShareLink(item: reportMarkdown) {
                            Label("Share", systemImage: "square.and.arrow.up")
                        }
                        .buttonStyle(.bordered)
                    }
                }
                .padding(.bottom)
            }
            .navigationTitle("Diagnostics")
            .toolbar {
                ToolbarItem(placement: .topBarLeading) {
                    Button("Close") { dismiss() }
                }
            }
        }
    }

    private func collectReport() async {
        isCollecting = true
        errorMessage = nil
        defer { isCollecting = false }

        do {
            let report = try await DiagnosticReport.collect(from: installerVM.sshClient)
            reportMarkdown = report.formattedMarkdown()
        } catch {
            errorMessage = error.localizedDescription
        }
    }
}
