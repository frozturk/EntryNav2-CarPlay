import Foundation
import Testing
@testable import InstallerCore

@Suite("CarPlay Config and Log Redactor")
struct CarPlayConfigAndRedactorTests {
    @Test func configRoundTripPreservesCommentsAndDiffs() throws {
        let initial = """
        # CarPlay configuration
        wired=0
        wireless=0
        log_level=info
        """
        var doc = try CarPlayConfigDocument(rawText: initial)
        #expect(doc.value(for: "wired") == "0")
        #expect(doc.value(for: "kombi_nav") == "1")

        try doc.setValue("1", for: "wired")
        try doc.setValue("debug", for: "log_level")
        let updated = doc.serialize()

        #expect(updated.contains("# CarPlay configuration"))
        #expect(updated.contains("wired=1"))
        #expect(updated.contains("log_level=debug"))

        let diff = CarPlayConfigDocument.diff(oldText: initial + "\n", newText: updated)
        #expect(diff.contains(where: { $0.kind == .removed && $0.text == "- wired=0" }))
        #expect(diff.contains(where: { $0.kind == .added && $0.text == "+ wired=1" }))
    }

    @Test func configValidationRejectsHashAndOutOfRangeAndPathTraversal() throws {
        var doc = try CarPlayConfigDocument(rawText: "")
        #expect(throws: CarPlayConfigError.self) { try doc.setValue("BMW #1", for: "oem_label") }
        #expect(throws: CarPlayConfigError.self) { try doc.setValue("F20 #test", for: "vehicle_model") }
        #expect(throws: CarPlayConfigError.self) { try doc.setValue("9999", for: "wired_available_current_ma") }
        #expect(throws: CarPlayConfigError.self) { try doc.setValue("../etc/passwd", for: "oem_icon") }
        #expect(throws: CarPlayConfigError.self) { try doc.setValue("usb0", for: "usb_port") }
        #expect(throws: CarPlayConfigError.self) { try doc.setValue("/dev/i2c-0:0x99", for: "mfi_i2c") }
        try doc.setValue("1-1.2", for: "usb_port")
        try doc.setValue("/dev/i2c-0:0x10", for: "mfi_i2c")
        try doc.setValue("", for: "mfi_i2c")
        try doc.setValue("/var/local/data/CarPlay/icon.png", for: "oem_icon")
        try doc.setValue("BMW iDrive", for: "oem_label")
    }

    @Test func rightHandDriveEmptyOmitsKeyAndDuplicatesAreDeduplicated() throws {
        let initial = """
        right_hand_drive=1
        wired=0
        wired=1
        """
        var doc = try CarPlayConfigDocument(rawText: initial)
        try doc.setValue("", for: "right_hand_drive")
        try doc.setValue("0", for: "wired")
        let out = doc.serialize()

        #expect(!out.contains("right_hand_drive"))
        let wiredLines = out.split(whereSeparator: \.isNewline).filter { $0.hasPrefix("wired=") }
        #expect(wiredLines == ["wired=0"])
    }

    @Test func logRedactorCoversAllSensitivePatterns() {
        let raw = """
        enet=169.254.1.0 local=127.0.0.1 lan=192.168.1.42
        mac_colon=AA:BB:CC:DD:EE:FF mac_dash=11-22-33-44-55-66
        bluez=/org/bluez/hci0/dev_AA_BB_CC_DD_EE_FF
        bdaddr=aabbccddeeff
        ipv6=fe80::a8bb:ccff:fedd:eeff%eth0
        vin_upper=WBA1A11090E123456 vin_lower=wba1a11090e123456
        ssid=MyHomeWiFi passwd=SuperSecret123 psk=AnotherSecret
        ssid="My BMW WiFi" psk='Quoted Secret 42' key=privkey99 token=tok123 device_name="Koray iPhone"
        udid=00008110-0012345678901234
        """
        let redacted = LogRedactor.redact(raw)

        #expect(redacted.contains("169.254.1.0"))
        #expect(redacted.contains("127.0.0.1"))

        #expect(!redacted.contains("192.168.1.42"))
        #expect(!redacted.contains("AA:BB:CC:DD:EE:FF"))
        #expect(!redacted.contains("11-22-33-44-55-66"))
        #expect(!redacted.contains("dev_AA_BB_CC_DD_EE_FF"))
        #expect(!redacted.contains("aabbccddeeff"))
        #expect(!redacted.contains("fe80::a8bb"))
        #expect(!redacted.contains("WBA1A11090E123456"))
        #expect(!redacted.contains("wba1a11090e123456"))
        #expect(!redacted.contains("MyHomeWiFi"))
        #expect(!redacted.contains("SuperSecret123"))
        #expect(!redacted.contains("AnotherSecret"))
        #expect(!redacted.contains("My BMW WiFi"))
        #expect(!redacted.contains("Quoted Secret 42"))
        #expect(!redacted.contains("privkey99"))
        #expect(!redacted.contains("tok123"))
        #expect(!redacted.contains("Koray iPhone"))
        #expect(!redacted.contains("00008110-0012345678901234"))
    }
}
