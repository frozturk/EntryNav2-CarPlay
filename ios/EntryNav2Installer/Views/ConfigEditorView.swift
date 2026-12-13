import InstallerCore
import SwiftUI

struct ConfigEditorView: View {
    @EnvironmentObject private var installerVM: InstallerViewModel
    @StateObject private var vm = ConfigEditorViewModel()
    @Environment(\.dismiss) private var dismiss

    @State private var showDiffConfirm = false

    private var sections: [String] {
        var seen = Set<String>()
        return CarPlayConfigSchema.specs.compactMap { spec in
            seen.insert(spec.section).inserted ? spec.section : nil
        }
    }

    var body: some View {
        NavigationStack {
            List {
                if let status = vm.statusMessage {
                    Text(status).font(.footnote).foregroundStyle(.green)
                }
                if let error = vm.errorMessage {
                    Text(error).font(.footnote).foregroundStyle(.red)
                }

                ForEach(sections, id: \.self) { section in
                    Section(section) {
                        ForEach(CarPlayConfigSchema.specs.filter { $0.section == section }) { spec in
                            configRow(for: spec)
                        }
                    }
                }
            }
            .navigationTitle("carplay.conf")
            .toolbar {
                ToolbarItem(placement: .topBarLeading) {
                    Button("Close") { dismiss() }
                }
                ToolbarItem(placement: .topBarTrailing) {
                    Button("Review & Save") {
                        showDiffConfirm = true
                    }
                    .disabled(!vm.hasChanges || vm.isSaving)
                }
            }
            .task {
                await vm.load(using: installerVM.sshClient)
            }
            .sheet(isPresented: $showDiffConfirm) {
                diffSheet
            }
        }
    }

    @ViewBuilder
    private func configRow(for spec: CarPlayConfigKeySpec) -> some View {
        let current = vm.document.value(for: spec.key)
        VStack(alignment: .leading, spacing: 4) {
            switch spec.kind {
            case .bool:
                Toggle(spec.label, isOn: Binding(
                    get: { ["1", "true", "yes", "on"].contains(current.lowercased()) },
                    set: { vm.update(key: spec.key, value: $0 ? "1" : "0") }
                ))
            case .choice(let options):
                Picker(spec.label, selection: Binding(
                    get: { current },
                    set: { vm.update(key: spec.key, value: $0) }
                )) {
                    ForEach(options, id: \.self) { opt in
                        Text(opt.isEmpty ? "(auto)" : opt).tag(opt)
                    }
                }
            case .intRange, .text, .absolutePath, .usbPortName, .mfiI2cSpec:
                HStack {
                    Text(spec.label)
                    Spacer()
                    TextField(spec.defaultValue, text: Binding(
                        get: { current },
                        set: { vm.update(key: spec.key, value: $0) }
                    ))
                    .multilineTextAlignment(.trailing)
                    .textInputAutocapitalization(.never)
                    .autocorrectionDisabled()
                    .frame(maxWidth: 160)
                }
            }
            Text("\(spec.key): \(spec.help)")
                .font(.caption2)
                .foregroundStyle(.secondary)
        }
    }

    private var diffSheet: some View {
        NavigationStack {
            ScrollView {
                LazyVStack(alignment: .leading, spacing: 2) {
                    ForEach(vm.diffLines) { line in
                        Text(line.text)
                            .font(.caption.monospaced())
                            .foregroundStyle(color(for: line.kind))
                            .frame(maxWidth: .infinity, alignment: .leading)
                    }
                }
                .padding()
            }
            .navigationTitle("Confirm Changes")
            .toolbar {
                ToolbarItem(placement: .topBarLeading) {
                    Button("Cancel") { showDiffConfirm = false }
                }
                ToolbarItem(placement: .topBarTrailing) {
                    Button("Save (.bak backup)") {
                        showDiffConfirm = false
                        Task { await vm.save(using: installerVM.sshClient) }
                    }
                    .buttonStyle(.borderedProminent)
                }
            }
        }
    }

    private func color(for kind: ConfigDiffLine.Kind) -> Color {
        switch kind {
        case .added: return .green
        case .removed: return .red
        case .unchanged: return .secondary
        }
    }
}
