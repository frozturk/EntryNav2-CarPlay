import SwiftUI

struct RootTabView: View {
    @EnvironmentObject private var installerVM: InstallerViewModel

    var body: some View {
        TabView {
            CarPlayTabView()
                .tabItem {
                    Label("CarPlay", systemImage: "car.fill")
                }

            SSHTabView()
                .tabItem {
                    Label("SSH", systemImage: "terminal.fill")
                }
        }
        .sheet(item: $installerVM.pendingHostKey) { prompt in
            HostKeyPromptSheet(prompt: prompt)
        }
        .alert(
            installerVM.pendingConfirmation?.request.title ?? "Confirm Action",
            isPresented: Binding(
                get: { installerVM.pendingConfirmation != nil },
                set: { isPresented in
                    if !isPresented, let pending = installerVM.pendingConfirmation {
                        pending.resolve(false)
                    }
                }
            )
        ) {
            Button("Cancel", role: .cancel) {
                installerVM.pendingConfirmation?.resolve(false)
            }
            Button("Proceed", role: .destructive) {
                installerVM.pendingConfirmation?.resolve(true)
            }
        } message: {
            if let req = installerVM.pendingConfirmation?.request {
                Text("\(req.message)\n\nCommand:\n\(req.commandPreview)")
            }
        }
    }
}
