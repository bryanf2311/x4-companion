import Foundation
import CoreBluetooth

/// Messages the device sends on its own rather than as replies to a request.
enum DeviceEvent {
    case hello(String)
    case openItem(app: String, item: String)
}

/// The device's reply to one request (one JSON line).
struct Reply {
    let ok: Bool
    let text: String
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
/// events from TX. Replies come back in the order requests were sent.
final class BLEClient: NSObject, ObservableObject {
    static let serviceUUID = CBUUID(string: "6E400001-B5A3-F393-E0A9-E50E24DCCA9E")
    static let rxUUID = CBUUID(string: "6E400002-B5A3-F393-E0A9-E50E24DCCA9E")
    static let txUUID = CBUUID(string: "6E400003-B5A3-F393-E0A9-E50E24DCCA9E")
    static let deviceName = "X4 Companion"

    @Published private(set) var status = "Not connected"
    @Published private(set) var isReady = false
    @Published private(set) var deviceInfo = ""

    /// Set by the app; called on the main queue for device-originated events.
    var onEvent: ((DeviceEvent) -> Void)?

    private var central: CBCentralManager!
    private var peripheral: CBPeripheral?
    private var rxChar: CBCharacteristic?
    private var wantsConnection = false
    private var retryCount = 0
    private var outbox = Data()
    private var inbox = Data()
    private var waiting: [CheckedContinuation<Reply, Never>] = []

    override init() {
        super.init()
        central = CBCentralManager(delegate: self, queue: .main)
    }

    // MARK: - Public API (main queue)

    func connect() {
        wantsConnection = true
        retryCount = 0
        if central.state == .poweredOn { startScan() }
    }

    func disconnect() {
        wantsConnection = false
        if let p = peripheral { central.cancelPeripheralConnection(p) }
        resetLink(reason: "Disconnected")
    }

    /// Sends a command and waits for the device's reply.
    func request(_ object: [String: Any]) async -> Reply {
        guard isReady else { return Reply(ok: false, text: "not connected") }
        guard let line = encode(object) else { return Reply(ok: false, text: "could not encode request") }
        return await withCheckedContinuation { (continuation: CheckedContinuation<Reply, Never>) in
            waiting.append(continuation)
            outbox.append(line)
            pump()
        }
    }

    /// Sends a line that gets no direct reply (the device answers with a hello event).
    func fire(_ object: [String: Any]) {
        guard isReady, let line = encode(object) else { return }
        outbox.append(line)
        pump()
    }

    /// Sends a book in 384-byte chunks, waiting for the device to ack each one.
    func sendFile(name: String, data: Data, onProgress: @escaping (Double) -> Void) async throws {
        let begin = await request(["t": "file", "op": "begin", "name": name, "size": data.count])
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

    // MARK: - Internals

    private func encode(_ object: [String: Any]) -> Data? {
        guard var data = try? JSONSerialization.data(withJSONObject: object, options: []) else { return nil }
        data.append(0x0A)
        return data
    }

    private func startScan() {
        status = "Scanning…"
        central.scanForPeripherals(withServices: [Self.serviceUUID], options: nil)
    }

    private func scheduleReconnect() {
        guard wantsConnection else { return }
        retryCount += 1
        let delay = Double(min(1 << min(retryCount, 5), 30))  // 2, 4, 8, 16, 30 seconds
        status = "Reconnecting in \(Int(delay))s"
        DispatchQueue.main.asyncAfter(deadline: .now() + delay) { [weak self] in
            guard let self, self.wantsConnection, !self.isReady, self.peripheral == nil else { return }
            if self.central.state == .poweredOn { self.startScan() }
        }
    }

    private func resetLink(reason: String) {
        isReady = false
        rxChar = nil
        outbox.removeAll()
        inbox.removeAll()
        let pending = waiting
        waiting.removeAll()
        for continuation in pending {
            continuation.resume(returning: Reply(ok: false, text: "disconnected"))
        }
        status = reason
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
    }

    private func handleLine(_ data: Data) {
        guard let object = (try? JSONSerialization.jsonObject(with: data)) as? [String: Any] else { return }

        if let type = object["t"] as? String {
            switch type {
            case "hello":
                let fw = object["fw"] as? String ?? "?"
                let reset = object["reset"] as? String ?? "?"
                let batt = object["batt"] as? Int ?? -1
                let sd = object["sd"] as? Bool ?? false
                let books = object["books"] as? Int ?? 0
                let text = "firmware \(fw) · boot reset: \(reset) · battery \(batt)% · SD \(sd ? "ok" : "missing") · \(books) books"
                deviceInfo = text
                onEvent?(.hello(text))
            case "event":
                if let app = object["app"] as? String, let item = object["item"] as? String {
                    onEvent?(.openItem(app: app, item: item))
                }
            default:
                break
            }
            return
        }

        if let ok = object["ok"] as? Bool, !waiting.isEmpty {
            let continuation = waiting.removeFirst()
            let text = (object["error"] as? String) ?? String(data: data, encoding: .utf8) ?? ""
            continuation.resume(returning: Reply(ok: ok, text: text))
        }
    }
}

// MARK: - CBCentralManagerDelegate

extension BLEClient: CBCentralManagerDelegate {
    func centralManagerDidUpdateState(_ central: CBCentralManager) {
        switch central.state {
        case .poweredOn:
            if wantsConnection && peripheral == nil {
                startScan()
            } else if !isReady {
                status = "Bluetooth on"
            }
        case .unauthorized:
            status = "Bluetooth permission denied (Settings > Privacy)"
        case .poweredOff:
            status = "Bluetooth is off"
        default:
            status = "Bluetooth unavailable"
        }
    }

    func centralManager(_ central: CBCentralManager,
                        didDiscover peripheral: CBPeripheral,
                        advertisementData: [String: Any],
                        rssi RSSI: NSNumber) {
        let name = (advertisementData[CBAdvertisementDataLocalNameKey] as? String) ?? peripheral.name
        guard name == Self.deviceName else { return }

        central.stopScan()
        self.peripheral = peripheral
        peripheral.delegate = self
        status = "Connecting…"
        central.connect(peripheral, options: nil)
    }

    func centralManager(_ central: CBCentralManager, didConnect peripheral: CBPeripheral) {
        retryCount = 0
        status = "Discovering services…"
        peripheral.discoverServices([Self.serviceUUID])
    }

    func centralManager(_ central: CBCentralManager,
                        didFailToConnect peripheral: CBPeripheral,
                        error: Error?) {
        self.peripheral = nil
        status = "Connect failed: \(error?.localizedDescription ?? "unknown")"
        scheduleReconnect()
    }

    func centralManager(_ central: CBCentralManager,
                        didDisconnectPeripheral peripheral: CBPeripheral,
                        error: Error?) {
        self.peripheral = nil
        resetLink(reason: "Disconnected\(error.map { " (\($0.localizedDescription))" } ?? "")")
        scheduleReconnect()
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
            if characteristic.uuid == Self.txUUID { peripheral.setNotifyValue(true, for: characteristic) }
        }
    }

    func peripheral(_ peripheral: CBPeripheral,
                    didUpdateNotificationStateFor characteristic: CBCharacteristic,
                    error: Error?) {
        guard characteristic.uuid == Self.txUUID, error == nil, characteristic.isNotifying else { return }
        if rxChar != nil {
            isReady = true
            status = "Connected to \(Self.deviceName)"
            // Ask for device info now that replies can reach us.
            fire(["t": "ping"])
        }
    }

    func peripheral(_ peripheral: CBPeripheral,
                    didUpdateValueFor characteristic: CBCharacteristic,
                    error: Error?) {
        guard characteristic.uuid == Self.txUUID, let data = characteristic.value else { return }
        handleIncoming(data)
    }

    func peripheralIsReady(toSendWriteWithoutResponse peripheral: CBPeripheral) {
        pump()
    }
}
