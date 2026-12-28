import Foundation
import CoreBluetooth

/// The `hello` event.
struct DeviceHello {
    let fw: String
    let reset: String
    let batt: Int
    let sd: Bool
    let books: Int
    let wifi: String
    let store: String
    let apps: Int
    let town: String

    var summary: String {
        "firmware \(fw) · boot reset: \(reset) · battery \(batt)% · SD \(sd ? "ok" : "missing") · \(books) books · \(apps) apps"
    }
}

/// Messages the device sends on its own rather than as replies to a request.
enum DeviceEvent {
    /// The link is subscribed: commands can be sent.
    case ready
    case hello(DeviceHello)
    case openItem(app: String, item: String)
    case appOpen(id: String, version: String, type: String)
    case appClose(id: String)
    /// `json` is the message's `data` value, serialized.
    case appMessage(id: String, json: String)
    case wifiState(ok: Bool, message: String)
    case netRequest(id: Int, url: String, max: Int)
    case netAck(id: Int, seq: Int)
    case netCancel(id: Int)
    case highlight(DeviceHighlight)
    case disconnected
}

/// The device's reply to one request (one JSON line).
struct Reply {
    let ok: Bool
    let text: String
    var object: [String: Any] = [:]
}

enum BLEError: LocalizedError {
    case rejected(String)

    var errorDescription: String? {
        switch self {
        case .rejected(let text): return text
        }
    }
}

/// BLE central for the X4 Companion firmware (UART-style service).
/// The phone writes newline-terminated JSON lines to RX and reads replies and
/// events from TX. One request is in flight at a time, so replies always match.
///
/// The central uses the main queue, so all state here is touched on the main thread.
final class BLEClient: NSObject, ObservableObject {
    /// Unique to the X4. Must match ble_link.cpp.
    static let serviceUUID = CBUUID(string: "F7291A74-F7FD-43AB-B8BB-954749FD88AB")
    static let rxUUID = CBUUID(string: "6E400002-B5A3-F393-E0A9-E50E24DCCA9E")
    static let txUUID = CBUUID(string: "6E400003-B5A3-F393-E0A9-E50E24DCCA9E")
    static let deviceName = "X4 Companion"
    static let maxLine = 1024

    private static let autoKey = "x4.autoReconnect"
    private static let knownKey = "x4.connectedBefore"

    private struct Pending {
        let line: Data
        let completion: (Reply) -> Void
    }

    @Published private(set) var status = "Not connected"
    @Published private(set) var isReady = false
    @Published private(set) var hello: DeviceHello?
    @Published private(set) var problem: String?
    @Published private(set) var isPaired = false
    @Published private(set) var autoReconnect = true

    /// Device events, in the order they arrived. Has a single consumer.
    let events: AsyncStream<DeviceEvent>
    private let eventSink: AsyncStream<DeviceEvent>.Continuation

    private var central: CBCentralManager!
    private var peripheral: CBPeripheral?
    private var rxChar: CBCharacteristic?

    private var queue: [Pending] = []
    private var inFlight: Pending?
    private var outbox = Data()
    private var inbox = Data()
    private var transferBusy = false
    private var linkGeneration = 0

    override init() {
        var sink: AsyncStream<DeviceEvent>.Continuation!
        events = AsyncStream<DeviceEvent> { sink = $0 }
        eventSink = sink
        super.init()
        let defaults = UserDefaults.standard
        isPaired = defaults.bool(forKey: Self.knownKey)
        // Reconnect on launch only to a device that has connected before.
        autoReconnect = isPaired && ((defaults.object(forKey: Self.autoKey) as? Bool) ?? true)
        central = CBCentralManager(delegate: self, queue: .main)
    }

    // MARK: - Public API

    @MainActor
    func connect() {
        setAutoReconnect(true)
        if peripheral == nil && central.state == .poweredOn { startScan() }
    }

    /// Stops the link and auto-reconnect.
    @MainActor
    func disconnect() {
        setAutoReconnect(false)
        if central.state == .poweredOn {
            central.stopScan()
            if let p = peripheral { central.cancelPeripheralConnection(p) }
        }
        peripheral = nil
        resetLink(reason: "Disconnected")
    }

    /// Stops the link and forgets the device.
    @MainActor
    func forget() {
        disconnect()
        UserDefaults.standard.removeObject(forKey: Self.knownKey)
        isPaired = false
        hello = nil
        status = "Not connected"
    }

    /// Sends a command and waits for the device's reply.
    @MainActor
    func request(_ object: [String: Any]) async -> Reply {
        guard let line = Self.encode(object) else { return Reply(ok: false, text: "could not encode request") }
        let activity = BackgroundActivity("x4-request")
        defer { activity.end() }
        return await withCheckedContinuation { (continuation: CheckedContinuation<Reply, Never>) in
            enqueue(line) { continuation.resume(returning: $0) }
        }
    }

    /// Sends a line that gets no reply (the phone relay).
    func sendLine(_ line: Data) {
        guard isReady else { return }
        outbox.append(line)
        pump()
    }

    /// Queues one newline-terminated line that expects a reply. Lines go out in call order.
    func enqueue(_ line: Data, completion: @escaping (Reply) -> Void) {
        guard isReady else {
            completion(Reply(ok: false, text: "not connected"))
            return
        }
        queue.append(Pending(line: line, completion: completion))
        sendNext()
    }

    /// Sends a file in 384-byte chunks, waiting for the device to ack each one.
    /// `kind` is nil for a book and "app" for a bundle.
    @MainActor
    func sendFile(name: String, data: Data, kind: String? = nil,
                  onProgress: @escaping (Double) -> Void) async throws {
        guard !transferBusy else { throw BLEError.rejected("another transfer is in progress") }
        transferBusy = true
        defer { transferBusy = false }

        var start: [String: Any] = ["t": "file", "op": "begin", "name": name, "size": data.count]
        if let kind { start["kind"] = kind }
        let begin = await request(start)
        guard begin.ok else { throw BLEError.rejected(begin.text) }

        let chunkSize = 384
        var offset = 0
        while offset < data.count {
            let end = min(offset + chunkSize, data.count)
            let b64 = data.subdata(in: offset..<end).base64EncodedString()
            let reply = await request(["t": "file", "op": "data", "b64": b64])
            guard reply.ok else {
                _ = await request(["t": "file", "op": "abort"])
                throw BLEError.rejected(reply.text)
            }
            offset = end
            onProgress(Double(offset) / Double(data.count))
        }

        let finish = await request(["t": "file", "op": "end"])
        guard finish.ok else { throw BLEError.rejected(finish.text) }
    }

    static func encode(_ object: [String: Any]) -> Data? {
        guard JSONSerialization.isValidJSONObject(object),
              var data = try? JSONSerialization.data(withJSONObject: object, options: [.withoutEscapingSlashes])
        else { return nil }
        data.append(0x0A)
        return data
    }

    // MARK: - Connection

    private func setAutoReconnect(_ value: Bool) {
        autoReconnect = value
        UserDefaults.standard.set(value, forKey: Self.autoKey)
    }

    /// A scan for one service stays active while the app is in the background,
    /// so this is also how the app reconnects when the X4 wakes.
    private func startScan() {
        status = "Scanning…"
        if let p = central.retrieveConnectedPeripherals(withServices: [Self.serviceUUID]).first {
            open(p)  // iOS already holds it, so it is not advertising
            return
        }
        central.scanForPeripherals(withServices: [Self.serviceUUID], options: nil)
    }

    private func open(_ p: CBPeripheral) {
        central.stopScan()
        peripheral = p
        p.delegate = self
        status = "Connecting…"
        central.connect(p, options: nil)
    }

    private func linkLost(_ lost: CBPeripheral, reason: String) {
        // Links we cancelled ourselves are no longer `peripheral`.
        guard lost.identifier == peripheral?.identifier else { return }
        peripheral = nil
        resetLink(reason: reason)
        if autoReconnect && central.state == .poweredOn { startScan() }
    }

    private func resetLink(reason: String) {
        linkGeneration += 1
        eventSink.yield(.disconnected)
        isReady = false
        rxChar = nil
        outbox.removeAll()
        inbox.removeAll()
        hello = nil
        status = reason

        var pending = queue
        queue.removeAll()
        if let current = inFlight { pending.insert(current, at: 0) }
        inFlight = nil
        for item in pending {
            item.completion(Reply(ok: false, text: "disconnected"))
        }
    }

    private func becomeReady() {
        guard !isReady, rxChar != nil else { return }
        isReady = true
        isPaired = true
        problem = nil
        status = "Waiting for the X4 to answer…"
        UserDefaults.standard.set(true, forKey: Self.knownKey)
        ping(attempt: 1, generation: linkGeneration)
        eventSink.yield(.ready)
    }

    /// Asks for device info, a few times in case the X4 is busy drawing.
    private func ping(attempt: Int, generation: Int) {
        guard generation == linkGeneration, isReady, hello == nil, attempt <= 5,
              let line = Self.encode(["t": "ping", "relay": true]) else { return }
        sendLine(line)
        Task { @MainActor [weak self] in
            try? await Task.sleep(nanoseconds: 2_000_000_000)
            self?.ping(attempt: attempt + 1, generation: generation)
        }
    }

    // MARK: - Data

    private func sendNext() {
        guard isReady, inFlight == nil, !queue.isEmpty else { return }
        let next = queue.removeFirst()
        inFlight = next
        outbox.append(next.line)
        pump()
    }

    /// Writes queued bytes in chunks the link accepts right now.
    private func pump() {
        guard let p = peripheral, let rx = rxChar else { return }
        let maxLen = max(20, p.maximumWriteValueLength(for: .withoutResponse))
        while !outbox.isEmpty && p.canSendWriteWithoutResponse {
            let n = min(maxLen, outbox.count)
            let chunk = Data(outbox.prefix(n))
            outbox.removeFirst(n)
            p.writeValue(chunk, for: rx, type: .withoutResponse)
        }
    }

    private func handleIncoming(_ data: Data) {
        inbox.append(data)
        while let newline = inbox.firstIndex(of: 0x0A) {
            let line = inbox.subdata(in: inbox.startIndex..<newline)
            inbox.removeSubrange(inbox.startIndex...newline)
            handleLine(line)
        }
        if inbox.count > 65536 { inbox.removeAll() }
    }

    private func handleLine(_ data: Data) {
        guard let object = (try? JSONSerialization.jsonObject(with: data)) as? [String: Any] else { return }

        if let type = object["t"] as? String {
            handleEvent(type, object)
            return
        }

        if let ok = object["ok"] as? Bool, let current = inFlight {
            inFlight = nil
            let text = (object["error"] as? String) ?? String(data: data, encoding: .utf8) ?? ""
            current.completion(Reply(ok: ok, text: text, object: object))
            sendNext()
        }
    }

    private func handleEvent(_ type: String, _ object: [String: Any]) {
        let id = object["id"] as? String ?? ""
        switch type {
        case "hello":
            let value = DeviceHello(fw: object["fw"] as? String ?? "?",
                                    reset: object["reset"] as? String ?? "?",
                                    batt: object["batt"] as? Int ?? -1,
                                    sd: object["sd"] as? Bool ?? false,
                                    books: object["books"] as? Int ?? 0,
                                    wifi: object["wifi"] as? String ?? "",
                                    store: object["store"] as? String ?? "",
                                    apps: object["apps"] as? Int ?? 0,
                                    town: object["town"] as? String ?? "")
            hello = value
            problem = nil
            status = "Connected to \(Self.deviceName)"
            eventSink.yield(.hello(value))
        case "event":
            if let app = object["app"] as? String, let item = object["item"] as? String {
                eventSink.yield(.openItem(app: app, item: item))
            }
        case "app_open":
            eventSink.yield(.appOpen(id: id,
                                     version: object["v"] as? String ?? "",
                                     type: object["type"] as? String ?? ""))
        case "app_close":
            eventSink.yield(.appClose(id: id))
        case "app_msg":
            let value: Any = object["data"] ?? NSNull()
            if let data = try? JSONSerialization.data(withJSONObject: value, options: [.fragmentsAllowed]),
               let json = String(data: data, encoding: .utf8) {
                eventSink.yield(.appMessage(id: id, json: json))
            }
        case "net":
            eventSink.yield(.netRequest(id: object["id"] as? Int ?? 0,
                                        url: object["url"] as? String ?? "",
                                        max: object["max"] as? Int ?? 0))
        case "netack":
            eventSink.yield(.netAck(id: object["id"] as? Int ?? 0, seq: object["seq"] as? Int ?? 0))
        case "netcancel":
            eventSink.yield(.netCancel(id: object["id"] as? Int ?? 0))
        case "highlight":
            guard let number = object["id"] as? Int, let text = object["text"] as? String else { break }
            eventSink.yield(.highlight(DeviceHighlight(id: number,
                                                       title: object["title"] as? String ?? "",
                                                       author: object["author"] as? String ?? "",
                                                       category: object["cat"] as? String ?? "books",
                                                       text: text,
                                                       at: object["at"] as? Int ?? 0)))
        case "wifistate":
            eventSink.yield(.wifiState(ok: object["ok"] as? Bool ?? false,
                                       message: object["msg"] as? String ?? ""))
        default:
            break
        }
    }
}

// MARK: - CBCentralManagerDelegate

extension BLEClient: CBCentralManagerDelegate {
    func centralManagerDidUpdateState(_ central: CBCentralManager) {
        switch central.state {
        case .poweredOn:
            status = "Bluetooth on"
            if autoReconnect && peripheral == nil { startScan() }
        case .unauthorized:
            peripheral = nil
            resetLink(reason: "Bluetooth permission denied (Settings > Privacy)")
        case .poweredOff:
            peripheral = nil
            resetLink(reason: "Bluetooth is off")
        default:
            peripheral = nil
            resetLink(reason: "Bluetooth unavailable")
        }
    }

    func centralManager(_ central: CBCentralManager,
                        didDiscover peripheral: CBPeripheral,
                        advertisementData: [String: Any],
                        rssi RSSI: NSNumber) {
        // Only the X4 has this service UUID, so the name is not needed
        // (in the background iOS may not deliver it).
        guard self.peripheral == nil else { return }
        open(peripheral)
    }

    func centralManager(_ central: CBCentralManager, didConnect peripheral: CBPeripheral) {
        status = "Discovering services…"
        peripheral.discoverServices([Self.serviceUUID])
    }

    func centralManager(_ central: CBCentralManager,
                        didFailToConnect peripheral: CBPeripheral,
                        error: Error?) {
        problem = error?.localizedDescription
        linkLost(peripheral, reason: "Connect failed")
    }

    func centralManager(_ central: CBCentralManager,
                        didDisconnectPeripheral peripheral: CBPeripheral,
                        error: Error?) {
        problem = error?.localizedDescription
        linkLost(peripheral, reason: "Disconnected")
    }
}

// MARK: - CBPeripheralDelegate

extension BLEClient: CBPeripheralDelegate {
    func peripheral(_ peripheral: CBPeripheral, didDiscoverServices error: Error?) {
        guard error == nil else {
            status = "Service discovery failed"
            return
        }
        for service in peripheral.services ?? [] where service.uuid == Self.serviceUUID {
            peripheral.discoverCharacteristics([Self.rxUUID, Self.txUUID], for: service)
        }
    }

    func peripheral(_ peripheral: CBPeripheral,
                    didDiscoverCharacteristicsFor service: CBService,
                    error: Error?) {
        guard error == nil else {
            status = "Characteristic discovery failed"
            return
        }
        var txChar: CBCharacteristic?
        for characteristic in service.characteristics ?? [] {
            if characteristic.uuid == Self.rxUUID { rxChar = characteristic }
            if characteristic.uuid == Self.txUUID { txChar = characteristic }
        }
        guard rxChar != nil, let tx = txChar else {
            status = "This device does not offer the X4 service"
            return
        }
        status = "Subscribing…"
        peripheral.setNotifyValue(true, for: tx)
    }

    func peripheral(_ peripheral: CBPeripheral,
                    didUpdateNotificationStateFor characteristic: CBCharacteristic,
                    error: Error?) {
        guard characteristic.uuid == Self.txUUID else { return }
        if let error {
            status = "Subscribe failed"
            problem = error.localizedDescription
            return
        }
        if characteristic.isNotifying { becomeReady() }
    }

    func peripheral(_ peripheral: CBPeripheral,
                    didUpdateValueFor characteristic: CBCharacteristic,
                    error: Error?) {
        guard characteristic.uuid == Self.txUUID, error == nil, let data = characteristic.value else { return }
        handleIncoming(data)
    }

    func peripheralIsReady(toSendWriteWithoutResponse peripheral: CBPeripheral) {
        pump()
    }
}
