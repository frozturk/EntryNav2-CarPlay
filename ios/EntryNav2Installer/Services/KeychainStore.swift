import Foundation
import InstallerCore
import Security

/// Device-only Keychain wrapper. Items use `kSecAttrAccessibleWhenUnlockedThisDeviceOnly`
/// so passwords and pinned SSH host keys are never backed up to iCloud or transferred to another device.
public final class KeychainStore: Sendable {
    private let service: String

    public init(service: String = "io.github.oguzkarcan.entrynav2installer") {
        self.service = service
    }

    public func saveData(_ data: Data, account: String) throws {
        let query: [String: Any] = [
            kSecClass as String: kSecClassGenericPassword,
            kSecAttrService as String: service,
            kSecAttrAccount as String: account
        ]
        SecItemDelete(query as CFDictionary)

        var addQuery = query
        addQuery[kSecValueData as String] = data
        addQuery[kSecAttrAccessible as String] = kSecAttrAccessibleWhenUnlockedThisDeviceOnly

        let status = SecItemAdd(addQuery as CFDictionary, nil)
        guard status == errSecSuccess else {
            throw NSError(domain: NSOSStatusErrorDomain, code: Int(status))
        }
    }

    public func loadData(account: String) -> Data? {
        let query: [String: Any] = [
            kSecClass as String: kSecClassGenericPassword,
            kSecAttrService as String: service,
            kSecAttrAccount as String: account,
            kSecReturnData as String: true,
            kSecMatchLimit as String: kSecMatchLimitOne
        ]
        var result: AnyObject?
        let status = SecItemCopyMatching(query as CFDictionary, &result)
        guard status == errSecSuccess else { return nil }
        return result as? Data
    }

    public func delete(account: String) {
        let query: [String: Any] = [
            kSecClass as String: kSecClassGenericPassword,
            kSecAttrService as String: service,
            kSecAttrAccount as String: account
        ]
        SecItemDelete(query as CFDictionary)
    }

    public func savePassword(_ password: String, for host: String) throws {
        try saveData(Data(password.utf8), account: "ssh-password-\(host)")
    }

    public func loadPassword(for host: String) -> String? {
        loadData(account: "ssh-password-\(host)").flatMap { String(data: $0, encoding: .utf8) }
    }

    public func deletePassword(for host: String) {
        delete(account: "ssh-password-\(host)")
    }
}

public actor KeychainHostKeyStore: HostKeyStore {
    private let keychain: KeychainStore

    public init(keychain: KeychainStore = KeychainStore()) {
        self.keychain = keychain
    }

    public func record(for host: String, port: Int) -> HostKeyRecord? {
        guard let data = keychain.loadData(account: "hostkey-\(host):\(port)") else { return nil }
        return try? JSONDecoder().decode(HostKeyRecord.self, from: data)
    }

    public func save(_ record: HostKeyRecord) throws {
        let data = try JSONEncoder().encode(record)
        try keychain.saveData(data, account: "hostkey-\(record.keyIdentifier)")
    }

    public func remove(host: String, port: Int) throws {
        keychain.delete(account: "hostkey-\(host):\(port)")
    }
}
