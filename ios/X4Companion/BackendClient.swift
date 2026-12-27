import Foundation

/// Your AI backend. The contract is in BACKEND.md in the repo.
struct Channel: Codable, Identifiable {
    let id: String
    let name: String
    let status: String?
    let unread: Int?

    var subtitle: String {
        var parts: [String] = []
        if let status, !status.isEmpty { parts.append(status) }
        if let unread, unread > 0 { parts.append("\(unread) new") }
        return parts.joined(separator: " · ")
    }
}

struct ChatMessage: Codable {
    let role: String  // "user" or "assistant"
    let text: String
}

enum BackendError: LocalizedError {
    case http(Int)
    case badURL

    var errorDescription: String? {
        switch self {
        case .http(let code): return "backend returned HTTP \(code)"
        case .badURL: return "backend URL is not valid"
        }
    }
}

struct BackendClient {
    let base: String   // no trailing slash
    let token: String

    func channels() async throws -> [Channel] {
        try await get("channels")
    }

    func messages(channel: String) async throws -> [ChatMessage] {
        try await get("channels/\(escape(channel))/messages?limit=20")
    }

    func send(channel: String, text: String) async throws {
        var request = try makeRequest("channels/\(escape(channel))/messages", method: "POST")
        request.setValue("application/json", forHTTPHeaderField: "Content-Type")
        request.httpBody = try JSONSerialization.data(withJSONObject: ["text": text])
        let (_, response) = try await URLSession.shared.data(for: request)
        try check(response)
    }

    // MARK: - Helpers

    private func get<T: Decodable>(_ path: String) async throws -> T {
        let request = try makeRequest(path, method: "GET")
        let (data, response) = try await URLSession.shared.data(for: request)
        try check(response)
        return try JSONDecoder().decode(T.self, from: data)
    }

    private func makeRequest(_ path: String, method: String) throws -> URLRequest {
        guard let url = URL(string: "\(base)/\(path)") else { throw BackendError.badURL }
        var request = URLRequest(url: url)
        request.httpMethod = method
        request.timeoutInterval = 20
        if !token.isEmpty {
            request.setValue("Bearer \(token)", forHTTPHeaderField: "Authorization")
        }
        return request
    }

    private func check(_ response: URLResponse) throws {
        guard let http = response as? HTTPURLResponse else { return }
        guard (200..<300).contains(http.statusCode) else { throw BackendError.http(http.statusCode) }
    }

    private func escape(_ value: String) -> String {
        value.addingPercentEncoding(withAllowedCharacters: .urlPathAllowed) ?? value
    }
}

enum BackendConfig {
    static let urlKey = "backendURL"
    static let tokenKey = "backendToken"

    static func current() -> BackendClient? {
        let raw = (UserDefaults.standard.string(forKey: urlKey) ?? "")
            .trimmingCharacters(in: .whitespacesAndNewlines)
        guard URL(string: raw)?.scheme != nil else { return nil }
        let base = raw.hasSuffix("/") ? String(raw.dropLast()) : raw
        return BackendClient(base: base, token: UserDefaults.standard.string(forKey: tokenKey) ?? "")
    }
}
