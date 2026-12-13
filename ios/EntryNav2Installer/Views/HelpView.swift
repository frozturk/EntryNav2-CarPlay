import SwiftUI

struct HelpView: View {
    @Environment(\.dismiss) private var dismiss

    var body: some View {
        NavigationStack {
            List {
                Section("1. Before Going to the Car") {
                    Text("While connected to Wi-Fi or cellular, tap 'Download & Verify Latest Release' on the CarPlay tab. The verified archive stays in memory/cache so you can install offline in the car.")
                }

                Section("2. Connecting iPhone to EntryNav2") {
                    Text("Plug a USB-C (or Lightning) Ethernet adapter into your iPhone, connect the BMW ENET cable between the adapter and the OBD-II port, and turn ignition ON.")
                    Text("iOS automatically detects the adapter and assigns a 169.254.x.x link-local IP. You can verify this in iOS Settings → Ethernet.")
                    Text("If auto-IP does not reach 169.254.1.0, set Configure IP to Manual in Settings → Ethernet: IP 169.254.1.50, Subnet Mask 255.255.0.0, Router empty.")
                }

                Section("3. Safety & Rollback") {
                    Text("• The installer always runs --compat and --dry-run before writing anything.\n• Any @block from --compat stops the install.\n• Use Kill Switch to disable carplayd immediately without remounting /.\n• Uninstall restores every touched file byte-for-byte.")
                }

                Section("4. After Install") {
                    Text("A full reboot (~3 minutes) is required to load the iDrive HMI plugin. Then open Media → Apple CarPlay → Start Apple CarPlay.")
                }
            }
            .navigationTitle("Offline Help")
            .toolbar {
                ToolbarItem(placement: .topBarTrailing) {
                    Button("Done") { dismiss() }
                }
            }
        }
    }
}
