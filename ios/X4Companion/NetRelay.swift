import Foundation

/// Internet for the X4: it names an address, the phone fetches it and streams the
/// body back over Bluetooth. See APPS.md, "Phone relay".
@MainActor
final class NetRelay {
    /// Raw bytes per line. Base64 keeps the line under the device's 1024 bytes.
    private static let chunkSize = 690
    /// Lines the X4 has room for before it has to acknowledge.
    private static let window = 6

    private final class Transfer {
        let id: Int
        var body = Data()
        var offset = 0
        var sent = 0
        var acked = 0
        var fetch: Task<Void, Never>?
        var activity: BackgroundActivity?
        init(id: Int) { self.id = id }
    }

    private let ble: BLEClient
    private let log: (String) -> Void
    private var transfer: Transfer?

    init(ble: BLEClient, log: @escaping (String) -> Void) {
        self.ble = ble
        self.log = log
    }

    func start(id: Int, url: String, max: Int) {
        finish()
        let current = Transfer(id: id)
        transfer = current
        current.activity = BackgroundActivity("x4-relay")
        guard let address = URL(string: url), ["http", "https"].contains(address.scheme?.lowercased() ?? "") else {
            return fail(current, "bad address")
        }
        log("Fetching for the X4: \(address.host ?? url)")
        current.fetch = Task { @MainActor [weak self] in
            do {
                var request = URLRequest(url: address)
                request.timeoutInterval = 25
                request.cachePolicy = .reloadIgnoringLocalCacheData
                let (data, response) = try await URLSession.shared.data(for: request)
                guard let self, self.transfer === current else { return }
                guard data.count <= max else { return self.fail(current, "file is too large") }
                current.body = data
                let status = (response as? HTTPURLResponse)?.statusCode ?? 0
                self.send(["t": "netr", "id": id, "status": status, "size": data.count])
                self.pump(current)
            } catch {
                guard let self, self.transfer === current else { return }
                self.fail(current, "iPhone could not reach the server")
            }
        }
    }

    func ack(id: Int, seq: Int) {
        guard let current = transfer, current.id == id else { return }
        current.acked = seq
        pump(current)
    }

    func cancel(id: Int) {
        if transfer?.id == id { finish() }
    }

    /// The link dropped: the X4 has given up on the transfer.
    func finish() {
        transfer?.fetch?.cancel()
        transfer?.activity?.end()
        transfer = nil
    }

    private func pump(_ current: Transfer) {
        while current.offset < current.body.count && current.sent - current.acked < Self.window {
            let end = min(current.offset + Self.chunkSize, current.body.count)
            let start = current.body.startIndex
            let chunk = current.body.subdata(in: (start + current.offset)..<(start + end))
            send(["t": "netd", "id": current.id, "seq": current.sent, "b64": chunk.base64EncodedString()])
            current.offset = end
            current.sent += 1
        }
        if current.offset >= current.body.count {
            send(["t": "nete", "id": current.id])
            finish()
        }
    }

    private func fail(_ current: Transfer, _ reason: String) {
        send(["t": "neterr", "id": current.id, "err": reason])
        log("X4 request failed: \(reason)")
        finish()
    }

    private func send(_ object: [String: Any]) {
        if let line = BLEClient.encode(object) { ble.sendLine(line) }
    }
}
