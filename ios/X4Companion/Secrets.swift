import Foundation
import Security

/// A setting an app asks for, from `secrets` in its manifest. Edited on the app's page.
struct AppSecret: Decodable, Identifiable {
    let key: String
    let label: String
    let help: String?
    /// True for values that need no hiding, such as a server address.
    let visible: Bool?

    var id: String { key }
}

/// Settings of phone apps, such as API keys. They live in the Keychain, never in the bundle or in
/// UserDefaults, and only the app's own phone.js can read them (see `x4.secret`).
enum AppSecrets {
    private static let service = "com.x4companion.appsecrets"

    private static func query(app: String, key: String) -> [String: Any] {
        [kSecClass as String: kSecClassGenericPassword,
         kSecAttrService as String: service,
         kSecAttrAccount as String: "\(app)/\(key)"]
    }

    static func get(app: String, key: String) -> String? {
        var query = query(app: app, key: key)
        query[kSecReturnData as String] = true
        query[kSecMatchLimit as String] = kSecMatchLimitOne
        var item: CFTypeRef?
        guard SecItemCopyMatching(query as CFDictionary, &item) == errSecSuccess,
              let data = item as? Data else { return nil }
        return String(data: data, encoding: .utf8)
    }

    /// An empty value removes the key. Returns false if the Keychain refused.
    @discardableResult
    static func set(app: String, key: String, value: String) -> Bool {
        let base = query(app: app, key: key)
        SecItemDelete(base as CFDictionary)
        let trimmed = value.trimmingCharacters(in: .whitespacesAndNewlines)
        if trimmed.isEmpty { return true }
        var add = base
        add[kSecValueData as String] = Data(trimmed.utf8)
        add[kSecAttrAccessible as String] = kSecAttrAccessibleAfterFirstUnlock
        return SecItemAdd(add as CFDictionary, nil) == errSecSuccess
    }

    static func remove(app: String, keys: [String]) {
        for key in keys {
            SecItemDelete(query(app: app, key: key) as CFDictionary)
        }
    }
}
