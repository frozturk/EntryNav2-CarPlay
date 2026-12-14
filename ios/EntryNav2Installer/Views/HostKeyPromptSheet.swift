import SwiftUI

struct HostKeyPromptSheet: View {
    let prompt: PendingHostKeyPrompt

    var body: some View {
        NavigationStack {
            VStack(alignment: .leading, spacing: 16) {
                Label("Verify Head Unit SSH Host Key", systemImage: "key.fill")
                    .font(.title3.bold())

                Text("First time connecting to \(prompt.record.host):\(prompt.record.port). Confirm the SHA-256 fingerprint below to pin this head unit. Future connections will be refused if this key changes.")
                    .font(.subheadline)
                    .foregroundStyle(.secondary)

                VStack(alignment: .leading, spacing: 6) {
                    Text("Algorithm: \(prompt.record.algorithm)")
                        .font(.caption.monospaced())
                    Text(prompt.record.sha256Fingerprint)
                        .font(.footnote.monospaced())
                        .textSelection(.enabled)
                }
                .padding()
                .frame(maxWidth: .infinity, alignment: .leading)
                .background(Color(.secondarySystemBackground))
                .clipShape(RoundedRectangle(cornerRadius: 10))

                Spacer()

                HStack {
                    Button("Reject", role: .cancel) {
                        prompt.resolve(false)
                    }
                    .buttonStyle(.bordered)
                    .frame(maxWidth: .infinity)

                    Button("Trust & Pin") {
                        prompt.resolve(true)
                    }
                    .buttonStyle(.borderedProminent)
                    .frame(maxWidth: .infinity)
                }
            }
            .padding()
            .interactiveDismissDisabled()
        }
    }
}
