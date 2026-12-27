import Foundation
import JavaScriptCore

/// Runs one app's phone.js with the `x4` API described in APPS.md.
@MainActor
final class PhoneRuntime {
    let id: String
    let version: String

    private let permissions: Set<String>
    private let secretKeys: Set<String>
    private let context: JSContext
    private var hooks: JSValue?
    private var alive = true
    private let send: (String) -> Void
    private let log: (String) -> Void

    private static let prelude = """
    (function (native) {
      var onOpen = null, onClose = null, onMessage = null, callbacks = {}, next = 1;
      var api = {
        onOpen: function (f) { onOpen = f; },
        onClose: function (f) { onClose = f; },
        onMessage: function (f) { onMessage = f; },
        send: function (data) {
          var s = JSON.stringify(data);
          native.send(s === undefined ? 'null' : s);
        },
        fetch: function (url, options, callback) {
          if (typeof options === 'function') { callback = options; options = {}; }
          var n = next++;
          callbacks[n] = callback;
          native.fetch(n, String(url), JSON.stringify(options || {}));
        },
        secret: function (key) {
          var s = native.secret(String(key));
          return s === null || s === undefined ? null : s;
        },
        storage: {
          get: function (key) {
            var s = native.get(String(key));
            return s ? JSON.parse(s) : null;
          },
          set: function (key, value) {
            var s = value === null ? undefined : JSON.stringify(value);
            native.set(String(key), s === undefined ? '' : s);
          }
        },
        log: function (text) { native.log(String(text)); }
      };
      return {
        api: api,
        open: function () { if (onOpen) onOpen(); },
        close: function () { if (onClose) onClose(); },
        message: function (json) { if (onMessage) onMessage(JSON.parse(json)); },
        fetched: function (n, status, text, error) {
          var f = callbacks[n];
          delete callbacks[n];
          if (f) f(status, text, error === '' ? null : error);
        }
      };
    })
    """

    /// `send` receives the JSON of an outgoing message's data.
    init?(bundle: XteBundle, send: @escaping (String) -> Void, log: @escaping (String) -> Void) {
        guard let script = bundle.phoneScript, let context = JSContext() else { return nil }
        self.context = context
        id = bundle.manifest.id
        version = bundle.manifest.version
        permissions = Set(bundle.manifest.permissions ?? [])
        secretKeys = Set((bundle.manifest.secrets ?? []).map { $0.key })
        self.send = send
        self.log = log

        let appID = bundle.manifest.id
        context.exceptionHandler = { _, exception in
            log("\(appID) error: \(exception?.toString() ?? "unknown")")
        }
        guard let native = JSValue(newObjectIn: context) else { return nil }
        install(into: native)
        guard let factory = context.evaluateScript(Self.prelude),
              let hooks = factory.call(withArguments: [native]),
              let api = hooks.objectForKeyedSubscript("api") else { return nil }
        self.hooks = hooks
        context.setObject(api, forKeyedSubscript: "x4" as NSString)
        context.evaluateScript(script)
    }

    func open() {
        call("open", [])
    }

    func message(_ json: String) {
        call("message", [json])
    }

    func close() {
        call("close", [])
        alive = false
        hooks = nil
    }

    private func call(_ name: String, _ arguments: [Any]) {
        guard alive else { return }
        _ = hooks?.invokeMethod(name, withArguments: arguments)
    }

    private func install(into native: JSValue) {
        let sendBlock: @convention(block) (String) -> Void = { [weak self] json in
            guard let self, self.alive else { return }
            self.send(json)
        }
        let logBlock: @convention(block) (String) -> Void = { [weak self] text in
            guard let self else { return }
            self.log("\(self.id): \(text)")
        }
        let getBlock: @convention(block) (String) -> String? = { [weak self] key in
            guard let self, self.allowed("storage") else { return nil }
            return self.stored()[key]
        }
        let setBlock: @convention(block) (String, String) -> Void = { [weak self] key, json in
            guard let self, self.allowed("storage") else { return }
            var values = self.stored()
            values[key] = json.isEmpty ? nil : json
            UserDefaults.standard.set(values, forKey: self.storageKey)
        }
        let secretBlock: @convention(block) (String) -> String? = { [weak self] key in
            guard let self, self.secretKeys.contains(key) else { return nil }
            return AppSecrets.get(app: self.id, key: key)
        }
        native.setObject(unsafeBitCast(secretBlock, to: AnyObject.self), forKeyedSubscript: "secret" as NSString)
        let fetchBlock: @convention(block) (Int, String, String) -> Void = { [weak self] number, url, options in
            self?.fetch(number, url, options)
        }
        native.setObject(unsafeBitCast(sendBlock, to: AnyObject.self), forKeyedSubscript: "send" as NSString)
        native.setObject(unsafeBitCast(logBlock, to: AnyObject.self), forKeyedSubscript: "log" as NSString)
        native.setObject(unsafeBitCast(getBlock, to: AnyObject.self), forKeyedSubscript: "get" as NSString)
        native.setObject(unsafeBitCast(setBlock, to: AnyObject.self), forKeyedSubscript: "set" as NSString)
        native.setObject(unsafeBitCast(fetchBlock, to: AnyObject.self), forKeyedSubscript: "fetch" as NSString)
    }

    private var storageKey: String { "x4.storage.\(id)" }

    private func stored() -> [String: String] {
        UserDefaults.standard.dictionary(forKey: storageKey) as? [String: String] ?? [:]
    }

    private func allowed(_ permission: String) -> Bool {
        if permissions.contains(permission) { return true }
        log("\(id): missing \"\(permission)\" permission")
        return false
    }

    /// Always answers asynchronously, so the callback never runs inside x4.fetch.
    private func fetch(_ number: Int, _ urlText: String, _ optionsJSON: String) {
        let activity = BackgroundActivity("x4-fetch")
        Task { @MainActor [weak self] in
            defer { activity.end() }
            var status = 0
            var text = ""
            var failure = ""
            if let self, self.allowed("net") {
                do {
                    let request = try Self.makeRequest(urlText, optionsJSON)
                    let (data, response) = try await URLSession.shared.data(for: request)
                    status = (response as? HTTPURLResponse)?.statusCode ?? 0
                    text = String(decoding: data, as: UTF8.self)
                } catch {
                    failure = error.localizedDescription
                }
            } else {
                failure = "permission denied"
            }
            self?.call("fetched", [number, status, text, failure])
        }
    }

    private static func makeRequest(_ urlText: String, _ optionsJSON: String) throws -> URLRequest {
        guard let url = URL(string: urlText), let scheme = url.scheme?.lowercased(),
              scheme == "http" || scheme == "https" else {
            throw StoreError.message("only http and https URLs are allowed")
        }
        var request = URLRequest(url: url)
        // Short enough to finish within iOS's background allowance.
        request.timeoutInterval = 20
        let options = (try? JSONSerialization.jsonObject(with: Data(optionsJSON.utf8))) as? [String: Any] ?? [:]
        if let method = options["method"] as? String { request.httpMethod = method.uppercased() }
        if let headers = options["headers"] as? [String: Any] {
            for (name, value) in headers { request.setValue("\(value)", forHTTPHeaderField: name) }
        }
        if let body = options["body"] as? String {
            request.httpBody = Data(body.utf8)
        } else if let body = options["body"], JSONSerialization.isValidJSONObject(body) {
            request.httpBody = try JSONSerialization.data(withJSONObject: body)
        }
        return request
    }
}
