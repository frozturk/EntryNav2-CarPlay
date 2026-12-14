import Foundation

/// Redacts sensitive personal / vehicle / credential data before sharing logs publicly.
/// Covers:
/// - Colon/dash MAC addresses (`AA:BB:CC:DD:EE:FF`, `AA-BB-CC-DD-EE-FF`)
/// - BlueZ D-Bus device paths (`dev_AA_BB_CC_DD_EE_FF`)
/// - Separatorless 12-hex MACs in MAC/BT/Wi-Fi key=value contexts
/// - IPv6 link-local addresses (`fe80::...`, which embed the interface MAC)
/// - 17-character VINs (both uppercase and lowercase)
/// - Credentials (`ssid=`, `passwd=`, `password=`, `psk=`, `wpa_passphrase=`, `secret=`, `key=`, `token=`), quoted or unquoted
/// - Device names (`device_name=`, `bt_name=`)
/// - Apple UDIDs (40-hex or 8-16 hyphenated)
/// - Non-`169.254.x.x` IPv4 addresses (preserving `127.0.0.1` and `0.0.0.0`)
public enum LogRedactor {
    private struct Rule {
        let regex: NSRegularExpression
        let replacement: String
    }

    private static let rules: [Rule] = {
        func make(_ pattern: String, _ replacement: String, options: NSRegularExpression.Options = []) -> Rule {
            let regex = try! NSRegularExpression(pattern: pattern, options: options)
            return Rule(regex: regex, replacement: replacement)
        }
        return [
            // Key/value secrets, Wi-Fi credentials, tokens, and device names (supports double-quoted, single-quoted, and unquoted values)
            make(#"(?i)\b(ssid|passwd|password|psk|wpa_passphrase|passphrase|secret|auth_key|api_key|key|token|device_name|bt_name)\s*([=:])\s*(?:"[^"\r\n]*"|'[^'\r\n]*'|[^\s,;"']+)"#, "$1$2<REDACTED>"),

            // BlueZ device paths: dev_AA_BB_CC_DD_EE_FF
            make(#"\bdev_(?:[0-9A-Fa-f]{2}_){5}[0-9A-Fa-f]{2}\b"#, "dev_<REDACTED_MAC>"),

            // Standard colon or dash MAC addresses
            make(#"\b(?:[0-9A-Fa-f]{2}[:-]){5}[0-9A-Fa-f]{2}\b"#, "<REDACTED_MAC>"),

            // Separatorless 12-hex MACs preceded by mac/bdaddr/bssid/bt_addr context
            make(#"(?i)\b(mac|bssid|bdaddr|bt_addr|hwaddr|ethaddr)(\s*[=:]\s*)[0-9a-f]{12}\b"#, "$1$2<REDACTED_MAC>"),

            // IPv6 link-local addresses (embed EUI-64 MAC)
            make(#"(?i)\bfe80:[0-9a-f:]+(?:%[A-Za-z0-9_.-]+)?"#, "<REDACTED_IPV6_LL>"),

            // Apple UDIDs: 40 hex chars or 00008110-0012345678901234
            make(#"\b[0-9A-Fa-f]{8}-[0-9A-Fa-f]{16}\b"#, "<REDACTED_UDID>"),
            make(#"(?i)\b(udid|serial|serial_number)(\s*[=:]\s*)[0-9a-fA-Z-]{10,48}\b"#, "$1$2<REDACTED_ID>"),
            make(#"\b[0-9a-fA-F]{40}\b"#, "<REDACTED_UDID>"),

            // 17-character VINs (exclude I, O, Q; both upper & lower case; BMW WBA/WBS/WBY/WBX/WMW/4US/5UX/3MW etc.)
            make(#"(?i)\b(?:wba|wbs|wby|wbx|wmw|4us|5ux|5ym|3mw|vba)[a-hj-npr-z0-9]{14}\b"#, "<REDACTED_VIN>"),
            make(#"(?i)\b(vin)(\s*[=:]\s*)[a-hj-npr-z0-9]{17}\b"#, "$1$2<REDACTED_VIN>")
        ]
    }()

    private static let ipv4Regex = try! NSRegularExpression(
        pattern: #"\b((?:25[0-5]|2[0-4]\d|1?\d?\d)(?:\.(?:25[0-5]|2[0-4]\d|1?\d?\d)){3})\b"#
    )

    public static func redact(_ input: String) -> String {
        var text = input
        for rule in rules {
            let range = NSRange(text.startIndex..<text.endIndex, in: text)
            text = rule.regex.stringByReplacingMatches(in: text, options: [], range: range, withTemplate: rule.replacement)
        }
        return redactNonLinkLocalIPv4(text)
    }

    private static func redactNonLinkLocalIPv4(_ input: String) -> String {
        let ns = input as NSString
        let matches = ipv4Regex.matches(in: input, options: [], range: NSRange(location: 0, length: ns.length))
        guard !matches.isEmpty else { return input }

        var output = input
        for match in matches.reversed() {
            guard let swiftRange = Range(match.range, in: output) else { continue }
            let ip = String(output[swiftRange])
            if ip.hasPrefix("169.254.") || ip == "127.0.0.1" || ip == "0.0.0.0" {
                continue
            }
            output.replaceSubrange(swiftRange, with: "<REDACTED_IP>")
        }
        return output
    }
}
