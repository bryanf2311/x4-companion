import Foundation

/// A passage highlighted in Books on the X4.
struct DeviceHighlight {
    let id: Int
    let title: String
    let author: String
    /// "books" or "articles".
    let category: String
    let text: String
    /// Seconds since 1970, or 0 if the X4's clock was not set.
    let at: Int
}

/// Sends highlights to Readwise with the token from the Readwise Reader app's page.
enum HighlightSync {
    enum Outcome {
        /// Readwise has it: the X4 can drop it from its queue.
        case sent
        /// Readwise will never accept it. It is dropped so the ones behind it can go.
        case refused(Int)
        /// Kept on the X4 for next time.
        case later(String)
    }

    private static let endpoint = URL(string: "https://readwise.io/api/v2/highlights/")!

    static func send(_ highlight: DeviceHighlight) async -> Outcome {
        guard let token = AppSecrets.get(app: "readwise", key: "token") else {
            return .later("add your token on the Readwise Reader app page")
        }
        var item: [String: Any] = [
            "text": String(highlight.text.prefix(8000)),
            "source_type": "x4_books",
            "category": highlight.category == "articles" ? "articles" : "books",
        ]
        if !highlight.title.isEmpty { item["title"] = String(highlight.title.prefix(500)) }
        if !highlight.author.isEmpty { item["author"] = String(highlight.author.prefix(1000)) }
        if highlight.at > 0 {
            item["highlighted_at"] = ISO8601DateFormatter()
                .string(from: Date(timeIntervalSince1970: TimeInterval(highlight.at)))
        }
        var request = URLRequest(url: endpoint, timeoutInterval: 20)
        request.httpMethod = "POST"
        request.setValue("Token \(token)", forHTTPHeaderField: "Authorization")
        request.setValue("application/json", forHTTPHeaderField: "Content-Type")
        do {
            request.httpBody = try JSONSerialization.data(withJSONObject: ["highlights": [item]])
            let (_, response) = try await URLSession.shared.data(for: request)
            let code = (response as? HTTPURLResponse)?.statusCode ?? 0
            if (200..<300).contains(code) { return .sent }
            if code == 400 { return .refused(code) }
            return .later("Readwise answered \(code)")
        } catch {
            return .later(error.localizedDescription)
        }
    }
}
