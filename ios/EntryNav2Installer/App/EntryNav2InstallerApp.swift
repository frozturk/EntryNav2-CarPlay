import SwiftUI

@main
struct EntryNav2InstallerApp: App {
    @StateObject private var installerVM = InstallerViewModel()
    @StateObject private var networkMonitor = EthernetNetworkMonitor()

    var body: some Scene {
        WindowGroup {
            RootTabView()
                .environmentObject(installerVM)
                .environmentObject(networkMonitor)
                .onAppear {
                    networkMonitor.start()
                }
                .onDisappear {
                    networkMonitor.stop()
                }
        }
    }
}
