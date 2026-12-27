import Foundation

/// Keeps the phone side of the app that is open on the X4.
@MainActor
final class PhoneAppHost {
    private let ble: BLEClient
    private let log: (String) -> Void

    private var runtime: PhoneRuntime?
    private var loadingID: String?
    private var loadNumber = 0
    private var incoming: [String] = []
    /// Lines waiting for the link (e.g. right after a background relaunch).
    private var outgoing: [(id: String, line: Data)] = []

    init(ble: BLEClient, log: @escaping (String) -> Void) {
        self.ble = ble
        self.log = log
    }

    func open(id: String, version: String?) {
        if let runtime, runtime.id == id, version == nil || version == runtime.version {
            runtime.open()  // sent again after a reconnect
            return
        }
        if loadingID == id { return }
        teardown()
        loadingID = id
        loadNumber += 1
        let number = loadNumber
        let activity = BackgroundActivity("x4-app-load")
        Task { @MainActor in
            defer { activity.end() }
            do {
                let bundle = try await self.load(id: id, version: version)
                guard number == self.loadNumber, self.loadingID == id else { return }
                self.start(bundle)
            } catch {
                guard number == self.loadNumber else { return }
                self.loadingID = nil
                self.incoming.removeAll()
                self.log("Could not load \(id): \(error.localizedDescription)")
            }
        }
    }

    func message(id: String, json: String) {
        if let runtime, runtime.id == id {
            runtime.message(json)
            return
        }
        // We may have missed app_open (relaunched in the background).
        if loadingID != id { open(id: id, version: nil) }
        if incoming.count < 20 { incoming.append(json) }
    }

    func close(id: String) {
        if runtime?.id == id || loadingID == id { teardown() }
    }

    /// The link is ready: send what was waiting.
    func flush() {
        let waiting = outgoing
        outgoing.removeAll()
        for item in waiting { transmit(id: item.id, line: item.line) }
    }

    private func load(id: String, version: String?) async throws -> XteBundle {
        if let bundle = StoreClient.cached(id: id, version: version) { return bundle }
        let index = try await StoreClient.index()
        guard let app = index.apps.first(where: { $0.id == id && (version == nil || $0.version == version) }) else {
            throw StoreError.message("version \(version ?? "?") is not in the store")
        }
        let data = try await StoreClient.download(app)
        return try XteBundle(data: data)
    }

    private func start(_ bundle: XteBundle) {
        let id = bundle.manifest.id
        loadingID = nil
        let log = self.log
        let created = PhoneRuntime(bundle: bundle, send: { [weak self] json in
            self?.send(id: id, json: json)
        }, log: log)
        guard let created else {
            incoming.removeAll()
            log("\(id) has no phone.js that can run")
            return
        }
        runtime = created
        created.open()
        let waiting = incoming
        incoming.removeAll()
        for json in waiting { created.message(json) }
    }

    private func teardown() {
        loadNumber += 1
        loadingID = nil
        incoming.removeAll()
        outgoing.removeAll()
        let old = runtime
        runtime = nil
        old?.close()
    }

    private func send(id: String, json: String) {
        guard runtime?.id == id else { return }
        let line = Data("{\"t\":\"app_msg\",\"id\":\"\(id)\",\"data\":\(json)}\n".utf8)
        guard line.count <= BLEClient.maxLine else {
            log("\(id): message is \(line.count) bytes, the limit is \(BLEClient.maxLine)")
            return
        }
        if ble.isReady {
            transmit(id: id, line: line)
        } else if outgoing.count < 20 {
            outgoing.append((id: id, line: line))
        }
    }

    private func transmit(id: String, line: Data) {
        let log = self.log
        ble.enqueue(line) { reply in
            if !reply.ok { log("\(id): message not delivered: \(reply.text)") }
        }
    }
}
