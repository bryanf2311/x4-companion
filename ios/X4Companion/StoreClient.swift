import Foundation
import CryptoKit

struct StoreApp: Decodable, Identifiable {
    let id: String
    let name: String
    let version: String
    let type: String?
    let description: String?
    let size: Int?
    let url: String
    let sha256: String
}

struct StoreFirmware: Decodable {
    let version: String
    let notes: String?
}

struct StoreIndex: Decodable {
    let apps: [StoreApp]
    let firmware: StoreFirmware?
}

/// An app on the X4, from the `apps` request.
struct InstalledApp: Codable, Equatable, Identifiable {
    let id: String
    let version: String
    let name: String
}

enum StoreError: LocalizedError {
    case noURL
    case http(Int)
    case message(String)

    var errorDescription: String? {
        switch self {
        case .noURL: return "No store address yet. Connect to the X4 once and it fills in by itself, or type it in Settings."
        case .http(let code): return "The store answered with an error (HTTP \(code))."
        case .message(let text): return text
        }
    }
}

/// The store server (static files) and the on-phone bundle cache.
enum StoreClient {
    static let urlKey = "storeURL"

    static func baseURL() throws -> URL {
        var raw = (UserDefaults.standard.string(forKey: urlKey) ?? "")
            .trimmingCharacters(in: .whitespacesAndNewlines)
        while raw.hasSuffix("/") { raw.removeLast() }
        guard let url = URL(string: raw + "/"), url.scheme != nil else { throw StoreError.noURL }
        return url
    }

    static func index() async throws -> StoreIndex {
        let data = try await get("index.json")
        return try JSONDecoder().decode(StoreIndex.self, from: data)
    }

    /// Downloads a bundle, checks its hash, signature, id and version, and caches it.
    static func download(_ app: StoreApp) async throws -> Data {
        let data = try await get(app.url)
        let hash = SHA256.hash(data: data).map { String(format: "%02x", $0) }.joined()
        guard hash == app.sha256.lowercased() else { throw StoreError.message("checksum mismatch for \(app.id)") }
        let bundle = try XteBundle(data: data)
        guard bundle.manifest.id == app.id, bundle.manifest.version == app.version else {
            throw StoreError.message("bundle does not match the store entry for \(app.id)")
        }
        if let file = cacheFile(id: app.id, version: app.version) {
            try? data.write(to: file, options: [.atomic, .completeFileProtectionUntilFirstUserAuthentication])
        }
        return data
    }

    /// A verified cached bundle. With no version, the most recently saved one for the id.
    static func cached(id: String, version: String?) -> XteBundle? {
        guard XteBundle.validID(id), let directory = cacheDirectory() else { return nil }
        var files: [URL] = []
        if let version {
            if let file = cacheFile(id: id, version: version) { files = [file] }
        } else {
            let all = (try? FileManager.default.contentsOfDirectory(
                at: directory, includingPropertiesForKeys: [.contentModificationDateKey])) ?? []
            func modified(_ url: URL) -> Date {
                (try? url.resourceValues(forKeys: [.contentModificationDateKey]))?.contentModificationDate
                    ?? .distantPast
            }
            files = all.filter { $0.lastPathComponent.hasPrefix(id + "@") }
                .sorted { modified($0) > modified($1) }
        }
        for file in files {
            if let data = try? Data(contentsOf: file), let bundle = try? XteBundle(data: data),
               bundle.manifest.id == id {
                return bundle
            }
        }
        return nil
    }

    private static func get(_ path: String) async throws -> Data {
        let base = try baseURL()
        guard let url = URL(string: path, relativeTo: base) else { throw StoreError.message("bad URL in store") }
        var request = URLRequest(url: url)
        request.timeoutInterval = 20
        request.cachePolicy = .reloadIgnoringLocalCacheData
        let (data, response) = try await URLSession.shared.data(for: request)
        if let http = response as? HTTPURLResponse, !(200..<300).contains(http.statusCode) {
            throw StoreError.http(http.statusCode)
        }
        return data
    }

    private static func cacheDirectory() -> URL? {
        guard let support = FileManager.default.urls(for: .applicationSupportDirectory,
                                                     in: .userDomainMask).first else { return nil }
        let directory = support.appendingPathComponent("bundles", isDirectory: true)
        try? FileManager.default.createDirectory(at: directory, withIntermediateDirectories: true)
        return directory
    }

    private static func cacheFile(id: String, version: String) -> URL? {
        let allowed = Set("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._-")
        let safe = String(version.map { allowed.contains($0) ? $0 : "_" })
        return cacheDirectory()?.appendingPathComponent("\(id)@\(safe).xte")
    }
}
