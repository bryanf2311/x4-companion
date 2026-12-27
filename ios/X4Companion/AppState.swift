import Foundation
import SwiftUI

struct LogEntry: Identifiable {
    let id = UUID()
    let text: String
}

/// Ties the device, your AI backend, and the on-device apps together.
/// The phone is the brain: the X4 only shows what this app pushes.
/// Created at launch (see AppDelegate), also for background relaunches.
@MainActor
final class AppState: ObservableObject {
    static let shared = AppState()

    let ble = BLEClient()

    @Published private(set) var log: [LogEntry] = []
    @Published private(set) var channels: [Channel] = []
    @Published var selectedChannel: String?
    @Published private(set) var sendProgress: Double?

    @Published private(set) var storeIndex: StoreIndex?
    @Published private(set) var storeError: String?
    @Published private(set) var installed: [InstalledApp] = []
    @Published private(set) var installingID: String?
    @Published private(set) var installProgress = 0.0
    @Published private(set) var wifiState: String?

    private var channelNames: [String: String] = [:]
    private var host: PhoneAppHost!
    private var relay: NetRelay!

    private init() {
        host = PhoneAppHost(ble: ble, log: { [weak self] text in self?.note(text) })
        relay = NetRelay(ble: ble, log: { [weak self] text in self?.note(text) })
        let events = ble.events
        Task { [weak self] in
            for await event in events {
                self?.handle(event)
            }
        }
    }

    func connect() {
        ble.connect()
    }

    func note(_ text: String) {
        let stamp = Date().formatted(date: .omitted, time: .standard)
        log.insert(LogEntry(text: "\(stamp)  \(text)"), at: 0)
        if log.count > 80 { log.removeLast() }
    }

    // MARK: - Device events

    private func handle(_ event: DeviceEvent) {
        switch event {
        case .ready:
            host.flush()
            Task { await refreshInstalled() }
        case .netRequest(let id, let url, let max):
            relay.start(id: id, url: url, max: max)
        case .netAck(let id, let seq):
            relay.ack(id: id, seq: seq)
        case .netCancel(let id):
            relay.cancel(id: id)
        case .disconnected:
            relay.finish()
        case .hello(let hello):
            note("Device: \(hello.summary)")
            let saved = UserDefaults.standard.string(forKey: StoreClient.urlKey) ?? ""
            if saved.isEmpty && !hello.store.isEmpty {
                UserDefaults.standard.set(hello.store, forKey: StoreClient.urlKey)
            }
        case .openItem(let app, let item):
            note("Tapped “\(item)” in \(app)")
            if app == "ai" {
                let activity = BackgroundActivity("x4-channel")
                Task {
                    await openChannel(id: item)
                    activity.end()
                }
            }
        case .appOpen(let id, let version, let type):
            note("Opened \(id) on the device")
            if type == "phone" {
                host.open(id: id, version: version.isEmpty ? nil : version)
            }
        case .appClose(let id):
            host.close(id: id)
        case .appMessage(let id, let json):
            host.message(id: id, json: json)
        case .wifiState(let ok, let message):
            wifiState = (ok ? "" : "Failed: ") + message
            note("Wi-Fi: \(message)")
        }
    }

    // MARK: - Store

    func refreshStore() async {
        do {
            storeIndex = try await StoreClient.index()
            storeError = nil
        } catch {
            storeError = error.localizedDescription
        }
        await refreshInstalled()
    }

    func refreshInstalled() async {
        guard ble.isReady else { return }
        let reply = await ble.request(["t": "apps"])
        guard reply.ok, let list = reply.object["apps"] as? [[String: Any]] else { return }
        installed = list.compactMap { entry in
            guard let id = entry["id"] as? String else { return nil }
            return InstalledApp(id: id, version: entry["v"] as? String ?? "?",
                                name: entry["name"] as? String ?? id)
        }
    }

    func install(_ app: StoreApp) async {
        guard installingID == nil else { return }
        installingID = app.id
        installProgress = 0
        let activity = BackgroundActivity("x4-install")
        defer {
            installingID = nil
            activity.end()
        }
        do {
            let data = try await StoreClient.download(app)
            try await ble.sendFile(name: "\(app.id).xte", data: data, kind: "app") { [weak self] progress in
                Task { @MainActor in self?.installProgress = progress }
            }
            note("Installed \(app.name) \(app.version)")
        } catch {
            note("Install of \(app.name) failed: \(error.localizedDescription)")
        }
        await refreshInstalled()
    }

    func uninstall(id: String) async {
        if await push(["t": "uninstall", "id": id]) { note("Uninstalled \(id)") }
        await refreshInstalled()
    }

    func runApp(id: String) async {
        await push(["t": "run", "id": id])
    }

    func updateFirmware() async {
        if await push(["t": "ota"]) { note("Opened the update screen on the X4") }
    }

    // MARK: - Wi-Fi

    /// `password` nil keeps the one saved on the device. The password is not stored on the phone.
    func sendWifi(ssid: String, password: String?, store: String) async {
        var message: [String: Any] = ["t": "wifi"]
        if !ssid.isEmpty {
            message["ssid"] = ssid
            if let password { message["pass"] = password }
        }
        if !store.isEmpty { message["store"] = store }
        guard message.count > 1 else { return }
        wifiState = nil
        if await push(message) { note("Sent Wi-Fi settings") }
    }

    func forgetWifi() async {
        wifiState = nil
        if await push(["t": "wifi", "forget": true]) { note("Device forgot its Wi-Fi") }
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
