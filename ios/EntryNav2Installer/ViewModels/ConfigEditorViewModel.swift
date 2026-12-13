import Foundation
import InstallerCore

@MainActor
final class ConfigEditorViewModel: ObservableObject {
    @Published private(set) var document: CarPlayConfigDocument
    @Published private(set) var originalText: String = ""
    @Published private(set) var isLoading: Bool = false
    @Published private(set) var isSaving: Bool = false
    @Published var statusMessage: String?
    @Published var errorMessage: String?

    init() {
        self.document = (try? CarPlayConfigDocument(rawText: "")) ?? CarPlayConfigDocument.empty
    }

    var diffLines: [ConfigDiffLine] {
        CarPlayConfigDocument.diff(oldText: originalText, newText: document.serialize())
    }

    var hasChanges: Bool {
        originalText != document.serialize()
    }

    func load(using client: any SSHClientProtocol) async {
        isLoading = true
        errorMessage = nil
        statusMessage = nil
        defer { isLoading = false }

        do {
            let data = try await client.download(remotePath: CarPlayCommands.remoteConfigPath)
            let text = String(data: data, encoding: .utf8) ?? ""
            document = try CarPlayConfigDocument(rawText: text)
            originalText = text
            statusMessage = "Loaded carplay.conf from head unit."
        } catch {
            // File may not exist yet on a fresh install; start from safe defaults.
            document = (try? CarPlayConfigDocument(rawText: "")) ?? CarPlayConfigDocument.empty
            originalText = ""
            statusMessage = "No existing carplay.conf found; editing safe defaults."
        }
    }

    func update(key: String, value: String) {
        errorMessage = nil
        do {
            try document.setValue(value, for: key)
        } catch {
            errorMessage = error.localizedDescription
        }
    }

    func save(using client: any SSHClientProtocol) async {
        isSaving = true
        errorMessage = nil
        statusMessage = nil
        defer { isSaving = false }

        do {
            let serialized = document.serialize()
            let prep = try await client.execute(CarPlayCommands.ensureConfigDirAndBackup)
            guard prep.succeeded else {
                throw SSHTransportError.uploadFailed(prep.combinedOutput)
            }
            try await client.upload(
                data: Data(serialized.utf8),
                remotePath: CarPlayCommands.remoteConfigPath
            )
            originalText = serialized
            statusMessage = "Saved carplay.conf (previous copy backed up to carplay.conf.bak)."
        } catch {
            errorMessage = error.localizedDescription
        }
    }
}

private extension CarPlayConfigDocument {
    static var empty: CarPlayConfigDocument {
        try! CarPlayConfigDocument(rawText: "")
    }
}
