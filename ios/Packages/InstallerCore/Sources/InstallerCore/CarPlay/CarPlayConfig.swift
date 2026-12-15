import Foundation

public enum ConfigValueKind: Equatable, Sendable {
    case bool
    case intRange(ClosedRange<Int>)
    case choice([String])
    case text(maxLength: Int)
    case absolutePath
    case usbPortName
    case mfiI2cSpec
}

public struct CarPlayConfigKeySpec: Equatable, Sendable, Identifiable {
    public let key: String
    public let label: String
    public let section: String
    public let kind: ConfigValueKind
    public let defaultValue: String
    public let help: String
    /// When true, setting value to "" omits the key from `carplay.conf` instead of writing `key=`.
    public let omitWhenEmpty: Bool

    public var id: String { key }

    public init(
        key: String,
        label: String,
        section: String,
        kind: ConfigValueKind,
        defaultValue: String,
        help: String,
        omitWhenEmpty: Bool = false
    ) {
        self.key = key
        self.label = label
        self.section = section
        self.kind = kind
        self.defaultValue = defaultValue
        self.help = help
        self.omitWhenEmpty = omitWhenEmpty
    }
}

public enum CarPlayConfigError: Error, Equatable, LocalizedError, Sendable {
    case invalidValue(key: String, reason: String)
    case syntaxError(line: Int, message: String)

    public var errorDescription: String? {
        switch self {
        case .invalidValue(let key, let reason):
            return "Invalid value for '\(key)': \(reason)"
        case .syntaxError(let line, let message):
            return "carplay.conf line \(line): \(message)"
        }
    }
}

public struct ConfigDiffLine: Equatable, Sendable, Identifiable {
    public enum Kind: Sendable {
        case unchanged
        case added
        case removed
    }

    public let id: Int
    public let kind: Kind
    public let text: String

    public init(id: Int, kind: Kind, text: String) {
        self.id = id
        self.kind = kind
        self.text = text
    }
}

/// Parser, validator, serializer, and diff generator for `/var/local/data/CarPlay/carplay.conf`.
/// Keys and ranges match `include/carplay/platform/safe_mode.hpp`, `src/platform/safe_mode.cpp`,
/// `src/platform/usb_host.cpp`, and `src/platform/mfi_i2c.cpp`.
public enum CarPlayConfigSchema {
    public static let specs: [CarPlayConfigKeySpec] = [
        // Transport
        .init(key: "enabled", label: "Daemon Enabled", section: "Transport", kind: .bool, defaultValue: "1", help: "Master enable switch for carplayd."),
        .init(key: "wired", label: "Wired USB CarPlay", section: "Transport", kind: .bool, defaultValue: "0", help: "Enable CarPlay over certified Lightning/USB-C data cable."),
        .init(key: "wireless", label: "Wireless CarPlay", section: "Transport", kind: .bool, defaultValue: "0", help: "Enable wireless CarPlay over Bluetooth SPP + wland AP."),
        .init(key: "mfi_i2c", label: "MFi Coprocessor I2C", section: "Transport", kind: .mfiI2cSpec, defaultValue: "/dev/i2c-0:0x10", help: "Format: /dev/i2c-0:0x10 (empty value explicitly opts out)."),
        .init(key: "usb_port", label: "USB Port Filter", section: "Transport", kind: .usbPortName, defaultValue: "", help: "Optional USB port name like 1-1 or 1-1.2 (empty = auto)."),
        .init(key: "wired_available_current_ma", label: "USB Charge Current (mA)", section: "Transport", kind: .intRange(500...2400), defaultValue: "1000", help: "Advertised USB charge current (500–2400 mA)."),
        .init(key: "wired_fast_reattach", label: "Fast USB Reattach", section: "Transport", kind: .bool, defaultValue: "1", help: "Speed up reconnection after unplug/replug."),
        .init(key: "usb_cfg_hold", label: "USB Config Hold", section: "Transport", kind: .bool, defaultValue: "1", help: "Hold USB configuration via udev rule."),
        .init(key: "usb_own_isolate", label: "USB Ownership Isolate", section: "Transport", kind: .bool, defaultValue: "1", help: "Restrict new Apple USB nodes to 0600."),
        .init(key: "usb_own_return", label: "USB Ownership Return", section: "Transport", kind: .choice(["reset", "chmod", "none"]), defaultValue: "reset", help: "How USB device ownership is returned on exit."),
        .init(key: "usb_config_stable_ms", label: "USB Stable Delay (ms)", section: "Transport", kind: .intRange(0...5000), defaultValue: "750", help: "Delay before taking USB config (0–5000 ms)."),

        // Display & UI
        .init(key: "touch", label: "Touchscreen Input", section: "Display & UI", kind: .bool, defaultValue: "1", help: "Forward touchscreen events to CarPlay."),
        .init(key: "volume_pill", label: "Volume Pill Overlay", section: "Display & UI", kind: .bool, defaultValue: "1", help: "Show Wayland/IVI Volume Pill overlay."),
        .init(key: "oem_icon_visible", label: "OEM Return Icon", section: "Display & UI", kind: .bool, defaultValue: "1", help: "Show BMW/MINI return-to-iDrive icon in CarPlay."),
        .init(key: "oem_label", label: "OEM Icon Label", section: "Display & UI", kind: .text(maxLength: 32), defaultValue: "", help: "Custom label for the OEM return icon (ASCII, max 32 chars)."),
        .init(key: "oem_icon", label: "OEM Icon Path", section: "Display & UI", kind: .absolutePath, defaultValue: "", help: "Optional absolute path to custom square PNG icon."),
        .init(key: "kombi_nav", label: "6WA Cluster Guidance", section: "Display & UI", kind: .bool, defaultValue: "1", help: "Send turn-by-turn navigation arrows to F-series 6WA cluster."),
        .init(key: "right_hand_drive", label: "Right-Hand Drive Override", section: "Display & UI", kind: .choice(["", "0", "1"]), defaultValue: "", help: "Empty = auto-detect from vehicle coding.", omitWhenEmpty: true),
        .init(key: "vehicle_model", label: "Vehicle Model Override", section: "Display & UI", kind: .text(maxLength: 48), defaultValue: "", help: "Empty = auto-detect (printable ASCII, max 48 chars)."),
        .init(key: "wireless_frame_pacing_ms", label: "Wireless Frame Pacing (ms)", section: "Display & UI", kind: .intRange(0...50), defaultValue: "25", help: "Frame pacing interval for wireless video (0–50 ms)."),

        // Audio & Safety
        .init(key: "audio_output", label: "Audio Output Route", section: "Audio & Safety", kind: .choice(["bluetooth", "carplay"]), defaultValue: "bluetooth", help: "Keep audio on the car's Bluetooth (pair the iPhone with the car), or route it via CarPlay PCM."),
        .init(key: "vmost_audio_route", label: "VMOST Audio Route", section: "Audio & Safety", kind: .bool, defaultValue: "1", help: "Use OEM 0x315/0x31A VMOST audio routing."),
        .init(key: "ddp_handoff", label: "DDP Handoff", section: "Audio & Safety", kind: .bool, defaultValue: "0", help: "Keep 0 to preserve native BMW Bluetooth audio without reboot."),
        .init(key: "log_level", label: "Log Level", section: "Audio & Safety", kind: .choice(["warn", "info", "debug"]), defaultValue: "info", help: "Daemon logging verbosity."),
        .init(key: "wired_firewall", label: "Wired IPv6 Firewall", section: "Audio & Safety", kind: .bool, defaultValue: "1", help: "Apply ip6tables rules when wired=1."),
        .init(key: "wireless_firewall", label: "Wireless Firewall", section: "Audio & Safety", kind: .bool, defaultValue: "1", help: "Apply firewall rules when wireless=1.")
    ]

    public static let specsByKey: [String: CarPlayConfigKeySpec] = Dictionary(
        uniqueKeysWithValues: specs.map { ($0.key, $0) }
    )

    private static let usbPortRegex = try! NSRegularExpression(pattern: #"^[0-9]+-[0-9]+(\.[0-9]+)*$"#)

    public static func validate(key: String, value: String) throws {
        // `safe_mode.cpp` strips '#' to end-of-line unconditionally, so '#' in any value truncates it.
        if value.contains("#") || value.contains("\n") || value.contains("\r") {
            throw CarPlayConfigError.invalidValue(key: key, reason: "Value cannot contain '#', newline, or carriage return.")
        }
        guard let spec = specsByKey[key] else { return }
        switch spec.kind {
        case .bool:
            let valid: Set<String> = ["0", "1", "true", "false", "TRUE", "FALSE", "yes", "no", "YES", "NO", "on", "off", "ON", "OFF"]
            guard valid.contains(value) else {
                throw CarPlayConfigError.invalidValue(key: key, reason: "Expected 0 or 1.")
            }
        case .intRange(let range):
            guard let num = Int(value), range.contains(num) else {
                throw CarPlayConfigError.invalidValue(key: key, reason: "Expected integer in \(range.lowerBound)...\(range.upperBound).")
            }
        case .choice(let options):
            guard options.contains(value) else {
                throw CarPlayConfigError.invalidValue(key: key, reason: "Expected one of: \(options.joined(separator: ", ")).")
            }
        case .text(let maxLength):
            guard value.count <= maxLength else {
                throw CarPlayConfigError.invalidValue(key: key, reason: "Maximum length is \(maxLength) characters.")
            }
            for scalar in value.unicodeScalars {
                guard scalar.value >= 0x20 && scalar.value <= 0x7E else {
                    throw CarPlayConfigError.invalidValue(key: key, reason: "Only printable ASCII characters are allowed.")
                }
            }
        case .absolutePath:
            if !value.isEmpty {
                guard value.hasPrefix("/"),
                      !value.contains(".."),
                      !value.contains("\t") else {
                    throw CarPlayConfigError.invalidValue(key: key, reason: "Expected an absolute path without '..'.")
                }
            }
        case .usbPortName:
            if !value.isEmpty {
                let range = NSRange(value.startIndex..<value.endIndex, in: value)
                guard value.count <= 32, usbPortRegex.firstMatch(in: value, range: range) != nil else {
                    throw CarPlayConfigError.invalidValue(key: key, reason: "Expected USB port name like '1-1' or '1-1.2'.")
                }
            }
        case .mfiI2cSpec:
            if !value.isEmpty {
                try validateMfiI2cSpec(key: key, value: value)
            }
        }
    }

    private static func validateMfiI2cSpec(key: String, value: String) throws {
        let parts = value.split(separator: ":", maxSplits: 1, omittingEmptySubsequences: false)
        let path = String(parts[0])
        guard path.hasPrefix("/"),
              !path.contains(".."),
              !path.contains(" "),
              !path.contains("\t") else {
            throw CarPlayConfigError.invalidValue(key: key, reason: "Expected device path like '/dev/i2c-0:0x10'.")
        }
        if parts.count == 2 {
            let addrStr = String(parts[1])
            let addr: Int?
            if addrStr.lowercased().hasPrefix("0x") {
                addr = Int(addrStr.dropFirst(2), radix: 16)
            } else {
                addr = Int(addrStr, radix: 10)
            }
            guard let parsed = addr, (0x01...0x7f).contains(parsed) else {
                throw CarPlayConfigError.invalidValue(key: key, reason: "I2C address must be a 7-bit address (0x01..0x7f).")
            }
        }
    }
}

public struct CarPlayConfigDocument: Equatable, Sendable {
    public var rawLines: [String]
    public var values: [String: String]
    public var removedKeys: Set<String>

    public init(rawText: String = "") throws {
        let lines = rawText.isEmpty
            ? []
            : rawText.split(omittingEmptySubsequences: false, whereSeparator: \.isNewline).map(String.init)
        self.rawLines = lines
        self.removedKeys = []
        var parsed: [String: String] = [:]

        for (idx, rawLine) in lines.enumerated() {
            let stripped: String
            if let hashIdx = rawLine.firstIndex(of: "#") {
                stripped = String(rawLine[..<hashIdx])
            } else {
                stripped = rawLine
            }
            let trimmed = stripped.trimmingCharacters(in: .whitespacesAndNewlines)
            if trimmed.isEmpty { continue }
            guard let eqIdx = trimmed.firstIndex(of: "=") else {
                throw CarPlayConfigError.syntaxError(line: idx + 1, message: "Expected key=value")
            }
            let key = String(trimmed[..<eqIdx]).trimmingCharacters(in: .whitespaces)
            let val = String(trimmed[trimmed.index(after: eqIdx)...]).trimmingCharacters(in: .whitespaces)
            guard !key.isEmpty else {
                throw CarPlayConfigError.syntaxError(line: idx + 1, message: "Empty key")
            }
            parsed[key] = val
        }
        self.values = parsed
    }

    public func value(for key: String) -> String {
        if let v = values[key] { return v }
        return CarPlayConfigSchema.specsByKey[key]?.defaultValue ?? ""
    }

    public mutating func setValue(_ newValue: String, for key: String) throws {
        let trimmed = newValue.trimmingCharacters(in: .whitespaces)
        try CarPlayConfigSchema.validate(key: key, value: trimmed)
        if trimmed.isEmpty && CarPlayConfigSchema.specsByKey[key]?.omitWhenEmpty == true {
            values.removeValue(forKey: key)
            removedKeys.insert(key)
        } else {
            removedKeys.remove(key)
            values[key] = trimmed
        }
    }

    /// Serializes while preserving existing comments, ordering, and unknown keys.
    /// Deduplicates any repeated keys in the original file so later lines cannot override an edit.
    public func serialize() -> String {
        var remaining = values
        var emittedKeys = Set<String>()
        var outLines: [String] = []

        for rawLine in rawLines {
            let stripped: String
            if let hashIdx = rawLine.firstIndex(of: "#") {
                stripped = String(rawLine[..<hashIdx])
            } else {
                stripped = rawLine
            }
            let trimmed = stripped.trimmingCharacters(in: .whitespacesAndNewlines)
            if let eqIdx = trimmed.firstIndex(of: "=") {
                let key = String(trimmed[..<eqIdx]).trimmingCharacters(in: .whitespaces)
                if removedKeys.contains(key) {
                    continue
                }
                if emittedKeys.contains(key) {
                    // Drop duplicate occurrences of a key we already emitted.
                    continue
                }
                if let updated = remaining.removeValue(forKey: key) {
                    emittedKeys.insert(key)
                    outLines.append("\(key)=\(updated)")
                    continue
                }
            }
            outLines.append(rawLine)
        }

        // Append newly added keys in deterministic schema order, then any extras alphabetically.
        let schemaOrder = CarPlayConfigSchema.specs.map(\.key)
        for key in schemaOrder {
            if let val = remaining.removeValue(forKey: key) {
                outLines.append("\(key)=\(val)")
            }
        }
        for key in remaining.keys.sorted() {
            if let val = remaining[key] {
                outLines.append("\(key)=\(val)")
            }
        }

        while outLines.last?.isEmpty == true {
            outLines.removeLast()
        }
        return outLines.isEmpty ? "" : outLines.joined(separator: "\n") + "\n"
    }

    public static func diff(oldText: String, newText: String) -> [ConfigDiffLine] {
        let oldLines = oldText.split(omittingEmptySubsequences: false, whereSeparator: \.isNewline).map(String.init)
        let newLines = newText.split(omittingEmptySubsequences: false, whereSeparator: \.isNewline).map(String.init)

        var result: [ConfigDiffLine] = []
        var nextID = 0
        let diff = newLines.difference(from: oldLines)

        var removedOffsets = Set<Int>()
        var insertedByOffset: [Int: [String]] = [:]
        for change in diff {
            switch change {
            case .remove(let offset, _, _):
                removedOffsets.insert(offset)
            case .insert(let offset, let element, _):
                insertedByOffset[offset, default: []].append(element)
            }
        }

        var oldIdx = 0
        var newIdx = 0
        while oldIdx < oldLines.count || newIdx < newLines.count {
            if oldIdx < oldLines.count && removedOffsets.contains(oldIdx) {
                result.append(ConfigDiffLine(id: nextID, kind: .removed, text: "- " + oldLines[oldIdx]))
                nextID += 1
                oldIdx += 1
            } else if let inserted = insertedByOffset[newIdx], !inserted.isEmpty {
                for line in inserted {
                    result.append(ConfigDiffLine(id: nextID, kind: .added, text: "+ " + line))
                    nextID += 1
                    newIdx += 1
                }
            } else if oldIdx < oldLines.count && newIdx < newLines.count {
                result.append(ConfigDiffLine(id: nextID, kind: .unchanged, text: "  " + oldLines[oldIdx]))
                nextID += 1
                oldIdx += 1
                newIdx += 1
            } else if oldIdx < oldLines.count {
                result.append(ConfigDiffLine(id: nextID, kind: .removed, text: "- " + oldLines[oldIdx]))
                nextID += 1
                oldIdx += 1
            } else {
                result.append(ConfigDiffLine(id: nextID, kind: .added, text: "+ " + newLines[newIdx]))
                nextID += 1
                newIdx += 1
            }
        }
        return result
    }
}
