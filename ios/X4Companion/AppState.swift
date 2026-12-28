import SwiftUI
import UIKit

struct LogEntry: Identifiable {
    let id = UUID()
    let text: String
}

/// What the phone knows about an app from its bundle.
struct AppDetails {
    let manifest: AppManifest
    let icon: UIImage?
}

/// Ties the X4, the store, the books and the phone side of apps together.
/// Created at launch (see AppDelegate), also for background relaunches.
@MainActor
final class AppState: ObservableObject {
    static let shared = AppState()

    let ble = BLEClient()
    let library = BookLibrary()

    @Published private(set) var log: [LogEntry] = []

    @Published private(set) var storeIndex: StoreIndex?
    @Published private(set) var storeError: String?
    /// Kept between launches, so app pages work while the X4 sleeps.
    @Published private(set) var installed: [InstalledApp] = []
    @Published private(set) var details: [String: AppDetails] = [:]
    @Published private(set) var installingID: String?
    @Published private(set) var installProgress = 0.0

    @Published private(set) var sendingBook: UUID?
    @Published private(set) var sendProgress = 0.0

    /// The last thing that went wrong, shown as an alert.
    @Published var alert: String?

    private static let installedKey = "x4.installed"
    private var refreshing = false
    private var sendingHighlights: Set<Int> = []
    private var host: PhoneAppHost!
    private var relay: NetRelay!

    private init() {
        if let data = UserDefaults.standard.data(forKey: Self.installedKey),
           let list = try? JSONDecoder().decode([InstalledApp].self, from: data) {
            installed = list
            loadDetails(list.map { $0.id })
        }
        host = PhoneAppHost(ble: ble, log: { [weak self] text in self?.note(text) })
        relay = NetRelay(ble: ble, log: { [weak self] text in self?.note(text) })
        let events = ble.events
        Task { [weak self] in
            for await event in events {
                self?.handle(event)
            }
        }
    }

    func note(_ text: String) {
        let stamp = Date().formatted(date: .omitted, time: .standard)
        log.insert(LogEntry(text: "\(stamp)  \(text)"), at: 0)
        if log.count > 80 { log.removeLast() }
    }

    private func fail(_ text: String) {
        note(text)
        alert = text
    }

    // MARK: - Device events

    /// The X4 sends the next highlight only after this one is acknowledged.
    private func syncHighlight(_ highlight: DeviceHighlight) {
        // It may send one again while it is still on its way.
        guard !sendingHighlights.contains(highlight.id) else { return }
        sendingHighlights.insert(highlight.id)
        let activity = BackgroundActivity("x4-highlight")
        Task { [weak self] in
            let outcome = await HighlightSync.send(highlight)
            defer { activity.end() }
            guard let self else { return }
            self.sendingHighlights.remove(highlight.id)
            var accepted = true
            switch outcome {
            case .sent:
                self.note("Highlight sent to Readwise")
            case .refused(let code):
                self.note("Readwise refused a highlight (\(code)). It is still saved on the X4.")
            case .later(let why):
                accepted = false
                self.note("Highlight not sent: \(why)")
            }
            if let line = BLEClient.encode(["t": "hl_ack", "id": highlight.id, "ok": accepted]) {
                self.ble.sendLine(line)
            }
        }
    }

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
        case .highlight(let highlight):
            syncHighlight(highlight)
        case .disconnected:
            relay.finish()
        case .hello(let hello):
            note("X4: \(hello.summary)")
            Task { await syncDashboard() }
            let saved = UserDefaults.standard.string(forKey: StoreClient.urlKey) ?? ""
            if saved.isEmpty && !hello.store.isEmpty {
                UserDefaults.standard.set(hello.store, forKey: StoreClient.urlKey)
                Task { await refreshStore() }
            }
        case .openItem(let app, let item):
            note("Tapped “\(item)” in \(app)")
        case .appOpen(let id, let version, let type):
            note("Opened \(id) on the X4")
            if type == "phone" {
                host.open(id: id, version: version.isEmpty ? nil : version)
            }
        case .appClose(let id):
            host.close(id: id)
        case .appMessage(let id, let json):
            host.message(id: id, json: json)
        case .wifiState(_, let message):
            note("X4 Wi-Fi: \(message)")
        }
    }

    // MARK: - Dashboard

    /// Gives a connected X4 the time, the brief code and a town chosen here.
    func syncDashboard() async {
        guard ble.isReady, let fw = ble.hello?.fw,
              fw.compare("0.4.0", options: .numeric) != .orderedAscending else { return }
        let message = DashStore.message()
        let reply = await ble.request(message)
        if reply.ok {
            DashStore.delivered(message)
        } else {
            note("Dashboard was not sent: \(reply.text)")
        }
    }

    // MARK: - Apps

    func refreshStore() async {
        guard !refreshing else { return }
        refreshing = true
        defer { refreshing = false }
        do {
            let index = try await StoreClient.index()
            storeIndex = index
            storeError = nil
            loadDetails(index.apps.map { $0.id })
            await refreshInstalled()
            // Bundles are small; they hold the icon and the app's settings.
            for app in index.apps where StoreClient.cached(id: app.id, version: app.version) == nil {
                if (try? await StoreClient.download(app)) != nil { loadDetails([app.id]) }
            }
        } catch {
            storeError = error.localizedDescription
            await refreshInstalled()
        }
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
        if let data = try? JSONEncoder().encode(installed) {
            UserDefaults.standard.set(data, forKey: Self.installedKey)
        }
        loadDetails(installed.map { $0.id })
    }

    private func loadDetails(_ ids: [String]) {
        for id in ids {
            guard let bundle = StoreClient.cached(id: id, version: nil) else { continue }
            details[id] = AppDetails(manifest: bundle.manifest, icon: bundle.icon.flatMap(EinkBitmap.image))
        }
    }

    func storeApp(_ id: String) -> StoreApp? { storeIndex?.apps.first { $0.id == id } }
    func installedApp(_ id: String) -> InstalledApp? { installed.first { $0.id == id } }

    func appName(_ id: String) -> String {
        storeApp(id)?.name ?? installedApp(id)?.name ?? details[id]?.manifest.name ?? id
    }

    /// The settings an app asks for. Empty if none.
    func settings(for id: String) -> [AppSecret] { details[id]?.manifest.secrets ?? [] }

    func needsSetup(_ id: String) -> Bool {
        settings(for: id).contains { AppSecrets.get(app: id, key: $0.key) == nil }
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
            loadDetails([app.id])
            try await ble.sendFile(name: "\(app.id).xte", data: data, kind: "app") { [weak self] progress in
                Task { @MainActor in self?.installProgress = progress }
            }
            note("Installed \(app.name) \(app.version)")
        } catch {
            fail("\(app.name) was not installed: \(error.localizedDescription)")
        }
        await refreshInstalled()
    }

    func uninstall(id: String) async {
        let keys = settings(for: id).map { $0.key }
        if await push(["t": "uninstall", "id": id]) {
            AppSecrets.remove(app: id, keys: keys)
            note("Uninstalled \(id)")
        }
        await refreshInstalled()
    }

    func runApp(id: String) async {
        await push(["t": "run", "id": id])
    }

    // MARK: - Firmware

    /// The store's firmware, if it is newer than what the connected X4 runs.
    var firmwareUpdate: StoreFirmware? {
        guard let offered = storeIndex?.firmware, let current = ble.hello?.fw,
              offered.version.compare(current, options: .numeric) == .orderedDescending else { return nil }
        return offered
    }

    func updateFirmware() async {
        if await push(["t": "ota"]) { note("Opened the update screen on the X4") }
    }

    // MARK: - Books

    func sendBook(_ book: Book) async {
        guard sendingBook == nil else { return }
        sendingBook = book.id
        sendProgress = 0
        let activity = BackgroundActivity("x4-book")
        UIApplication.shared.isIdleTimerDisabled = true  // iOS slows the link when the screen locks
        defer {
            sendingBook = nil
            UIApplication.shared.isIdleTimerDisabled = false
            activity.end()
        }
        do {
            let data = try library.deviceFile(book)
            try await ble.sendFile(name: book.deviceName, data: data) { [weak self] progress in
                Task { @MainActor in self?.sendProgress = progress }
            }
            library.update(book.id) { $0.sentAt = Date() }
            note("Sent \(book.title) to the X4")
        } catch {
            fail("“\(book.title)” was not sent: \(error.localizedDescription)")
        }
    }

    func addBooks(_ urls: [URL]) async {
        for url in urls {
            do {
                try await library.add(url)
            } catch {
                fail("“\(url.lastPathComponent)” was not added: \(error.localizedDescription)")
            }
        }
    }

    // MARK: - Requests

    @discardableResult
    private func push(_ object: [String: Any]) async -> Bool {
        let reply = await ble.request(object)
        if !reply.ok { fail("The X4 said: \(reply.text)") }
        return reply.ok
    }
}
