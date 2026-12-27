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

    var summary: String {
        "firmware \(fw) · boot reset: \(reset) · battery \(batt)% · SD \(sd ? "ok" : "missing") · \(books) books · \(apps) apps"
    }
}

/// Messages the device sends on its own rather than as replies to a request.
enum DeviceEvent {
    /// The link is paired, encrypted and subscribed: commands can be sent.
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

/// BLE central for the X4 Companion firmware (Nordic UART-style service).
/// The phone writes newline-terminated JSON lines to RX and reads replies and
/// events from TX. One request is in flight at a time, so replies always match.
///
/// The central uses the main queue, so all state here is touched on the main thread.
final class BLEClient: NSObject, ObservableObject {
    static let serviceUUID = CBUUID(string: "6E400001-B5A3-F393-E0A9-E50E24DCCA9E")
    static let rxUUID = CBUUID(string: "6E400002-B5A3-F393-E0A9-E50E24DCCA9E")
    static let txUUID = CBUUID(string: "6E400003-B5A3-F393-E0A9-E50E24DCCA9E")
    static let deviceName = "X4 Companion"
    static let maxLine = 1024

    private static let restoreID = "x4-central"
    private static let peripheralKey = "x4.peripheralID"
    private static let autoKey = "x4.autoReconnect"
    private static let pairingHelp = "The connection failed. Open iPhone Settings > Bluetooth > X4 Companion > Forget This Device, then tap Connect."

    private enum Stage { case idle, connecting, discovering, pairing, ready }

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
    private var txChar: CBCharacteristic?
    private var stage = Stage.idle
    /// Set by the Connect button: also scan, not only reconnect the known device.
    private var scanRequested = false
    /// Set when pairing fails, so that we do not loop. Cleared by Connect.
    private var paused = false
    private var pingAcked = false
    /// The X4 has answered on this link, so it also knows the phone is there.
    private var heardDevice = false
    private var pairAttempts = 0
    private var linkGeneration = 0

    private var queue: [Pending] = []
    private var inFlight: Pending?
    private var sequence = 0
    private var outbox = Data()
    private var inbox = Data()
    private var transferBusy = false

    override init() {
        var sink: AsyncStream<DeviceEvent>.Continuation!
        events = AsyncStream<DeviceEvent> { sink = $0 }
        eventSink = sink
        super.init()
        let defaults = UserDefaults.standard
        isPaired = defaults.string(forKey: Self.peripheralKey) != nil
        autoReconnect = (defaults.object(forKey: Self.autoKey) as? Bool) ?? true
        central = CBCentralManager(delegate: self, queue: .main,
                                   options: [CBCentralManagerOptionRestoreIdentifierKey: Self.restoreID])
    }

    // MARK: - Public API

    @MainActor
    func connect() {
        setAutoReconnect(true)
        paused = false
        problem = nil
        scanRequested = true
        if isReady { return }
        // Drop a half-set-up link so that it starts over.
        if let p = peripheral, stage == .discovering || stage == .pairing {
            central.cancelPeripheralConnection(p)
            peripheral = nil
            resetLink(reason: "Connecting…")
        }
        if central.state == .poweredOn { begin() }
    }

    /// Stops the link and auto-reconnect.
    @MainActor
    func disconnect() {
        setAutoReconnect(false)
        scanRequested = false
        dropLink(reason: "Disconnected")
    }

    /// Stops the link and forgets the device.
    @MainActor
    func forget() {
        disconnect()
        UserDefaults.standard.removeObject(forKey: Self.peripheralKey)
        isPaired = false
        hello = nil
        problem = nil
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

    private var knownID: UUID? {
        UserDefaults.standard.string(forKey: Self.peripheralKey).flatMap { UUID(uuidString: $0) }
    }

    private var shouldConnect: Bool {
        autoReconnect && !paused && (scanRequested || knownID != nil)
    }

    /// Connects to the known device (a pending connect never times out) and,
    /// if asked for or nothing is known, scans.
    private func begin() {
        guard central.state == .poweredOn, shouldConnect else { return }
        if peripheral == nil {
            var found: CBPeripheral?
            if let id = knownID { found = central.retrievePeripherals(withIdentifiers: [id]).first }
            if found == nil {
                found = central.retrieveConnectedPeripherals(withServices: [Self.serviceUUID]).first
            }
            peripheral = found
        }
        if let p = peripheral {
            p.delegate = self
            if p.state == .connected {
                discover(p)
            } else {
                stage = .connecting
                status = "Waiting for the X4…"
                central.connect(p, options: nil)
            }
        }
        if scanRequested || peripheral == nil {
            if peripheral == nil { status = "Scanning…" }
            central.scanForPeripherals(withServices: [Self.serviceUUID], options: nil)
        }
    }

    private func discover(_ p: CBPeripheral) {
        stage = .discovering
        status = "Discovering services…"
        p.discoverServices([Self.serviceUUID])
    }

    private func dropLink(reason: String) {
        if central.state == .poweredOn {
            central.stopScan()
            if let p = peripheral { central.cancelPeripheralConnection(p) }
        }
        peripheral = nil
        resetLink(reason: reason)
    }

    private func pauseForPairing() {
        paused = true
        scanRequested = false
        problem = Self.pairingHelp
        dropLink(reason: "Pairing failed")
    }

    private func resetLink(reason: String) {
        linkGeneration += 1
        eventSink.yield(.disconnected)
        stage = .idle
        isReady = false
        rxChar = nil
        txChar = nil
        pingAcked = false
        heardDevice = false
        outbox.removeAll()
        inbox.removeAll()
        status = reason

        var pending = queue
        queue.removeAll()
        if let current = inFlight { pending.insert(current, at: 0) }
        inFlight = nil
        for item in pending {
            item.completion(Reply(ok: false, text: "disconnected"))
        }
    }

    // MARK: - Pairing

    private func writePing() {
        guard let p = peripheral, let rx = rxChar, let line = Self.encode(["t": "ping", "relay": true]) else { return }
        p.writeValue(line, for: rx, type: .withResponse)
    }

    private static func isSecurityError(_ error: Error) -> Bool {
        let e = error as NSError
        guard e.domain == CBATTErrorDomain else { return false }
        return e.code == CBATTError.Code.insufficientAuthentication.rawValue
            || e.code == CBATTError.Code.insufficientEncryption.rawValue
    }

    private func retryPairing() {
        pairAttempts += 1
        guard pairAttempts <= 15 else {
            pauseForPairing()
            return
        }
        status = "Connecting…"
        let generation = linkGeneration
        let attempt = pairAttempts
        Task { @MainActor [weak self] in
            try? await Task.sleep(nanoseconds: 2_000_000_000)
            guard let self, self.linkGeneration == generation, self.pairAttempts == attempt,
                  self.stage == .pairing else { return }
            if !self.pingAcked {
                self.writePing()
            } else if let p = self.peripheral, let tx = self.txChar {
                p.setNotifyValue(true, for: tx)
            }
        }
    }

    private func finishIfReady() {
        guard stage == .pairing, pingAcked, let p = peripheral, let tx = txChar, tx.isNotifying else { return }
        stage = .ready
        scanRequested = false
        problem = nil
        isReady = true
        isPaired = true
        status = "Waiting for the X4 to answer…"
        UserDefaults.standard.set(p.identifier.uuidString, forKey: Self.peripheralKey)
        // The first ping's hello may have gone out before we were subscribed.
        awaitHello(attempt: 1, generation: linkGeneration)
        eventSink.yield(.ready)
    }

    /// Pings until the X4 answers. "Paired" alone does not mean the X4 sees us.
    private func awaitHello(attempt: Int, generation: Int) {
        guard generation == linkGeneration, isReady, !heardDevice else { return }
        if attempt > 5 {
            problem = "The X4 is not answering. On the X4 open Settings > Status and check the Bluetooth line."
            if let p = peripheral { central.cancelPeripheralConnection(p) }
            return
        }
        if let line = Self.encode(["t": "ping", "relay": true]) {
            outbox.append(line)
            pump()
        }
        Task { @MainActor [weak self] in
            try? await Task.sleep(nanoseconds: 2_000_000_000)
            self?.awaitHello(attempt: attempt + 1, generation: generation)
        }
    }

    // MARK: - Data

    private func sendNext() {
        guard isReady, inFlight == nil, !queue.isEmpty else { return }
        let next = queue.removeFirst()
        inFlight = next
        sequence += 1
        let number = sequence
        outbox.append(next.line)
        pump()
        // A missing reply would shift every later one, so reconnect to resynchronize.
        Task { @MainActor [weak self] in
            try? await Task.sleep(nanoseconds: 60_000_000_000)
            guard let self, self.sequence == number, self.inFlight != nil, let p = self.peripheral else { return }
            self.central.cancelPeripheralConnection(p)
        }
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
                                    apps: object["apps"] as? Int ?? 0)
            hello = value
            heardDevice = true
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
    func centralManager(_ central: CBCentralManager, willRestoreState dict: [String: Any]) {
        let restored = dict[CBCentralManagerRestoredStatePeripheralsKey] as? [CBPeripheral] ?? []
        let match = restored.first { $0.identifier == knownID } ?? restored.first
        if let match {
            peripheral = match
            match.delegate = self
        }
    }

    func centralManagerDidUpdateState(_ central: CBCentralManager) {
        switch central.state {
        case .poweredOn:
            status = "Bluetooth on"
            if shouldConnect {
                begin()
            } else if let p = peripheral {
                central.cancelPeripheralConnection(p)
                peripheral = nil
            }
        case .unauthorized:
            resetLink(reason: "Bluetooth permission denied (Settings > Privacy)")
        case .poweredOff:
            peripheral = nil
            resetLink(reason: "Bluetooth is off")
        case .resetting:
            peripheral = nil
            resetLink(reason: "Bluetooth is resetting")
        default:
            resetLink(reason: "Bluetooth unavailable")
        }
    }

    func centralManager(_ central: CBCentralManager,
                        didDiscover peripheral: CBPeripheral,
                        advertisementData: [String: Any],
                        rssi RSSI: NSNumber) {
        let name = (advertisementData[CBAdvertisementDataLocalNameKey] as? String) ?? peripheral.name
        guard name == Self.deviceName || peripheral.identifier == knownID else { return }
        guard stage == .idle || stage == .connecting else { return }

        central.stopScan()
        if let old = self.peripheral, old.identifier != peripheral.identifier {
            central.cancelPeripheralConnection(old)
        }
        self.peripheral = peripheral
        peripheral.delegate = self
        stage = .connecting
        status = "Connecting…"
        central.connect(peripheral, options: nil)
    }

    func centralManager(_ central: CBCentralManager, didConnect peripheral: CBPeripheral) {
        guard peripheral.identifier == self.peripheral?.identifier else {
            central.cancelPeripheralConnection(peripheral)
            return
        }
        self.peripheral = peripheral
        central.stopScan()
        discover(peripheral)
    }

    func centralManager(_ central: CBCentralManager,
                        didFailToConnect peripheral: CBPeripheral,
                        error: Error?) {
        linkLost(peripheral, error: error)
    }

    func centralManager(_ central: CBCentralManager,
                        didDisconnectPeripheral peripheral: CBPeripheral,
                        error: Error?) {
        linkLost(peripheral, error: error)
    }

    private func linkLost(_ lost: CBPeripheral, error: Error?) {
        // Links we cancelled ourselves are no longer `peripheral`.
        guard lost.identifier == peripheral?.identifier else { return }
        if let code = (error as? CBError)?.code,
           code == .peerRemovedPairingInformation || code == .encryptionTimedOut {
            pauseForPairing()
            return
        }
        resetLink(reason: "Disconnected\(error.map { " (\($0.localizedDescription))" } ?? "")")
        if shouldConnect && central.state == .poweredOn {
            // Stays pending until the X4 wakes, also while the app is suspended.
            stage = .connecting
            central.connect(lost, options: nil)
        } else {
            peripheral = nil
        }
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
        for characteristic in service.characteristics ?? [] {
            if characteristic.uuid == Self.rxUUID { rxChar = characteristic }
            if characteristic.uuid == Self.txUUID { txChar = characteristic }
        }
        guard rxChar != nil, let tx = txChar else {
            status = "This device does not offer the X4 service"
            return
        }
        // Either of these makes iOS show its pairing dialog if there is no bond yet.
        stage = .pairing
        pingAcked = false
        pairAttempts = 0
        status = "Connecting…"
        peripheral.setNotifyValue(true, for: tx)
        writePing()
    }

    func peripheral(_ peripheral: CBPeripheral,
                    didWriteValueFor characteristic: CBCharacteristic,
                    error: Error?) {
        guard characteristic.uuid == Self.rxUUID, stage == .pairing else { return }
        if let error {
            if Self.isSecurityError(error) {
                retryPairing()
            } else {
                status = "Pairing failed: \(error.localizedDescription)"
                problem = Self.pairingHelp
            }
            return
        }
        pingAcked = true
        if let tx = txChar, !tx.isNotifying {
            peripheral.setNotifyValue(true, for: tx)
        }
        finishIfReady()
    }

    func peripheral(_ peripheral: CBPeripheral,
                    didUpdateNotificationStateFor characteristic: CBCharacteristic,
                    error: Error?) {
        guard characteristic.uuid == Self.txUUID, stage == .pairing else { return }
        if let error {
            // Before the ping is acked, the ping retry resubscribes.
            if !Self.isSecurityError(error) {
                status = "Subscribe failed: \(error.localizedDescription)"
            } else if pingAcked {
                retryPairing()
            }
            return
        }
        finishIfReady()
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
