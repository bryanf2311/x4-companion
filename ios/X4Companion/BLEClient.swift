import Foundation
import CoreBluetooth
import Combine

/// One message pushed to the X4. Encoded as a single JSON line.
struct PushMessage: Codable {
    let app: String
    let title: String
    let body: String
}

/// BLE central for the X4 Companion firmware (Nordic UART-style service).
/// Phone writes newline-terminated JSON lines to RX; device notifies acks on TX.
final class BLEClient: NSObject, ObservableObject {
    static let serviceUUID = CBUUID(string: "6E400001-B5A3-F393-E0A9-E50E24DCCA9E")
    static let rxUUID = CBUUID(string: "6E400002-B5A3-F393-E0A9-E50E24DCCA9E")
    static let txUUID = CBUUID(string: "6E400003-B5A3-F393-E0A9-E50E24DCCA9E")
    static let deviceName = "X4 Companion"

    @Published private(set) var status = "Not connected"
    @Published private(set) var isReady = false
    @Published private(set) var lastAck = ""

    private var central: CBCentralManager!
    private var peripheral: CBPeripheral?
    private var rxChar: CBCharacteristic?
    private var outbox = Data()
    private var inbox = Data()
    private var wantsConnection = false

    override init() {
        super.init()
        central = CBCentralManager(delegate: self, queue: nil)
    }

    /// Starts scanning for the X4 and connects to the first match.
    func connect() {
        wantsConnection = true
        if central.state == .poweredOn {
            startScan()
        }
    }

    func disconnect() {
        wantsConnection = false
        if let p = peripheral {
            central.cancelPeripheralConnection(p)
        }
    }

    /// Queues one message. Returns false if the X4 is not connected.
    @discardableResult
    func send(_ message: PushMessage) -> Bool {
        guard isReady else {
            status = "Not connected"
            return false
        }
        guard let json = try? JSONEncoder().encode(message) else { return false }
        outbox.append(json)
        outbox.append(0x0A)  // newline terminates the line on the device
        pump()
        return true
    }

    // MARK: - Private

    private func startScan() {
        status = "Scanning…"
        central.scanForPeripherals(withServices: [Self.serviceUUID], options: nil)
    }

    /// Writes queued bytes in chunks no larger than the link allows.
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
        while let nl = inbox.firstIndex(of: 0x0A) {
            let lineData = inbox.subdata(in: inbox.startIndex..<nl)
            inbox.removeSubrange(inbox.startIndex...nl)
            if let text = String(data: lineData, encoding: .utf8) {
                DispatchQueue.main.async { self.lastAck = text }
            }
        }
    }
}

// MARK: - CBCentralManagerDelegate

extension BLEClient: CBCentralManagerDelegate {
    func centralManagerDidUpdateState(_ central: CBCentralManager) {
        switch central.state {
        case .poweredOn:
            status = "Bluetooth on"
            if wantsConnection { startScan() }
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
        // Only connect to our device, identified by its advertised name.
        let name = advertisementData[CBAdvertisementDataLocalNameKey] as? String
            ?? peripheral.name
        guard name == Self.deviceName else { return }

        central.stopScan()
        self.peripheral = peripheral
        peripheral.delegate = self
        status = "Connecting…"
        central.connect(peripheral, options: nil)
    }

    func centralManager(_ central: CBCentralManager, didConnect peripheral: CBPeripheral) {
        status = "Discovering services…"
        peripheral.discoverServices([Self.serviceUUID])
    }

    func centralManager(_ central: CBCentralManager,
                        didFailToConnect peripheral: CBPeripheral,
                        error: Error?) {
        status = "Connect failed: \(error?.localizedDescription ?? "unknown")"
        self.peripheral = nil
    }

    func centralManager(_ central: CBCentralManager,
                        didDisconnectPeripheral peripheral: CBPeripheral,
                        error: Error?) {
        isReady = false
        rxChar = nil
        outbox.removeAll()
        inbox.removeAll()
        status = "Disconnected"
        self.peripheral = nil
        if wantsConnection, central.state == .poweredOn {
            startScan()  // reconnect automatically while the app wants a link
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
        for c in service.characteristics ?? [] {
            if c.uuid == Self.rxUUID { rxChar = c }
            if c.uuid == Self.txUUID { peripheral.setNotifyValue(true, for: c) }
        }
        if rxChar != nil {
            isReady = true
            status = "Connected to \(Self.deviceName)"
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
