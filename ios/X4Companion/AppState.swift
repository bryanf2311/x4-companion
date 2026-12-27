import Foundation
import SwiftUI

/// Ties the device, your AI backend, and the on-device apps together.
/// The phone is the brain: the X4 only shows what this app pushes.
@MainActor
final class AppState: ObservableObject {
    let ble = BLEClient()

    @Published private(set) var log: [String] = []
    @Published private(set) var channels: [Channel] = []
    @Published var selectedChannel: String?
    @Published private(set) var sendProgress: Double?

    private var channelNames: [String: String] = [:]

    init() {
        ble.onEvent = { [weak self] event in
            Task { @MainActor in self?.handle(event) }
        }
    }

    func connect() {
        ble.connect()
    }

    func note(_ text: String) {
        let stamp = Date().formatted(date: .omitted, time: .standard)
        log.insert("\(stamp)  \(text)", at: 0)
        if log.count > 80 { log.removeLast() }
    }

    // MARK: - Device events

    private func handle(_ event: DeviceEvent) {
        switch event {
        case .hello(let text):
            note("Device: \(text)")
        case .openItem(let app, let item):
            note("Tapped “\(item)” in \(app)")
            if app == "ai" {
                Task { await openChannel(id: item) }
            }
        }
    }

    // MARK: - Pushing to the device

    @discardableResult
    func push(_ object: [String: Any]) async -> Bool {
        let reply = await ble.request(object)
        if !reply.ok { note("Device said: \(reply.text)") }
        return reply.ok
    }

    /// Pushes your AI channels as a list app on the device.
    func syncChannels() async {
        guard let backend = BackendConfig.current() else {
            note("Set your backend URL in Settings first")
            return
        }
        do {
            let list = try await backend.channels()
            channels = list
            channelNames = Dictionary(list.map { ($0.id, $0.name) }, uniquingKeysWith: { first, _ in first })
            let items: [[String: Any]] = list.map { channel in
                ["id": channel.id, "label": channel.name, "sub": channel.subtitle]
            }
            if await push(["t": "app", "id": "ai", "title": "AI", "type": "list", "items": items]) {
                note("Pushed \(list.count) AI channels to the device")
            }
        } catch {
            note("Backend error: \(error.localizedDescription)")
        }
    }

    /// Loads a channel's recent messages and shows them on the device.
    func openChannel(id: String) async {
        guard let backend = BackendConfig.current() else {
            note("Set your backend URL in Settings first")
            return
        }
        let name = channelNames[id] ?? id
        do {
            let messages = try await backend.messages(channel: id)
            let lines = messages.suffix(12).map { ($0.role == "user" ? "You: " : "AI: ") + $0.text }
            let body = lines.isEmpty ? "No messages yet." : lines.joined(separator: "\n\n")
            selectedChannel = id
            if await push(["t": "app", "id": "chat", "title": name, "type": "text",
                           "body": String(body.prefix(1800))]) {
                await push(["t": "open", "id": "chat"])
                note("Showing “\(name)” on the device")
            }
        } catch {
            note("Backend error: \(error.localizedDescription)")
        }
    }

    /// Sends a message to the channel currently open on the device.
    func sendToSelectedChannel(_ text: String) async {
        guard let id = selectedChannel else {
            note("Tap a channel on the device first")
            return
        }
        guard let backend = BackendConfig.current() else {
            note("Set your backend URL in Settings first")
            return
        }
        do {
            try await backend.send(channel: id, text: text)
            note("Sent to \(channelNames[id] ?? id)")
            await openChannel(id: id)
        } catch {
            note("Send failed: \(error.localizedDescription)")
        }
    }

    func pushDemo() async {
        let stamp = Date().formatted(date: .omitted, time: .shortened)
        let ok = await push(["t": "app", "id": "demo", "title": "Hello from iPhone", "type": "text",
                             "body": "Sent at \(stamp). Apps, AI status and books all come from this phone."])
        if ok {
            await push(["t": "open", "id": "demo"])
            note("Pushed demo message")
        }
    }

    /// Pushes an app defined as JSON. See PROTOCOL.md for the format.
    func pushCustom(_ text: String) async {
        guard let data = text.data(using: .utf8),
              let object = (try? JSONSerialization.jsonObject(with: data)) as? [String: Any] else {
            note("Custom app must be one JSON object")
            return
        }
        if await push(object) { note("Pushed custom app") }
    }

    /// Sends a .txt or .md file from the Files app to the device's /books folder.
    func sendBook(_ url: URL) async {
        let scoped = url.startAccessingSecurityScopedResource()
        defer { if scoped { url.stopAccessingSecurityScopedResource() } }
        do {
            let data = try Data(contentsOf: url)
            let name = Self.deviceSafeName(url.lastPathComponent)
            note("Sending \(name) (\(data.count / 1024) KB)…")
            try await ble.sendFile(name: name, data: data) { [weak self] progress in
                Task { @MainActor in self?.sendProgress = progress }
            }
            sendProgress = nil
            note("Book on device: \(name)")
        } catch {
            sendProgress = nil
            note("Book send failed: \(error.localizedDescription)")
        }
    }

    /// The device accepts letters, digits, '.', '-' and '_' only.
    static func deviceSafeName(_ name: String) -> String {
        let allowed = Set("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._-")
        var out = String(name.map { allowed.contains($0) ? $0 : "_" })
        if out.hasPrefix(".") { out = "book" + out }
        return String(out.prefix(40))
    }
}
