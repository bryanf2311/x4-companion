import SwiftUI
import UniformTypeIdentifiers

struct ContentView: View {
    @StateObject private var state = AppState.shared

    var body: some View {
        TabView {
            DeviceTab(state: state, ble: state.ble)
                .tabItem { Label("Device", systemImage: "antenna.radiowaves.left.and.right") }
            StoreTab(state: state, ble: state.ble)
                .tabItem { Label("Store", systemImage: "bag") }
            AppsTab(state: state, ble: state.ble)
                .tabItem { Label("Push", systemImage: "square.grid.2x2") }
            BooksTab(state: state, ble: state.ble)
                .tabItem { Label("Books", systemImage: "books.vertical") }
            SettingsTab(state: state, ble: state.ble)
                .tabItem { Label("Settings", systemImage: "gearshape") }
        }
    }
}

// MARK: - Device

struct DeviceTab: View {
    @ObservedObject var state: AppState
    @ObservedObject var ble: BLEClient

    var body: some View {
        NavigationView {
            Form {
                Section("Connection") {
                    LabeledContent("Status", value: ble.status)
                    if let problem = ble.problem {
                        Text(problem).font(.footnote).foregroundStyle(.red)
                    }
                    if !ble.isReady {
                        Button("Connect") { state.connect() }
                    }
                    if ble.isReady || (ble.isPaired && ble.autoReconnect) {
                        Button("Disconnect") { ble.disconnect() }
                    }
                    if ble.isPaired {
                        Button("Forget device", role: .destructive) { ble.forget() }
                    }
                    if let hello = ble.hello {
                        Text(hello.summary).font(.footnote)
                    }
                }
                Section("Activity") {
                    if state.log.isEmpty {
                        Text("Nothing yet.").foregroundStyle(.secondary)
                    }
                    ForEach(state.log) { entry in
                        Text(entry.text).font(.caption.monospaced())
                    }
                }
            }
            .navigationTitle("X4 Companion")
        }
    }
}

// MARK: - Apps

struct AppsTab: View {
    @ObservedObject var state: AppState
    @ObservedObject var ble: BLEClient
    @State private var reply = ""
    @State private var customJSON = """
    {"t":"app","id":"hello","title":"Hello","type":"text","body":"Edit this JSON and push it."}
    """

    var body: some View {
        NavigationView {
            Form {
                Section("AI") {
                    Button("Sync AI channels to device") {
                        Task { await state.syncChannels() }
                    }
                    .disabled(!ble.isReady)
                    if let id = state.selectedChannel {
                        Text("Open on device: \(id)").font(.footnote)
                        TextField("Message", text: $reply)
                        Button("Send") {
                            let text = reply
                            reply = ""
                            Task { await state.sendToSelectedChannel(text) }
                        }
                        .disabled(reply.isEmpty || !ble.isReady)
                    }
                }
                Section("Test") {
                    Button("Push demo message") {
                        Task { await state.pushDemo() }
                    }
                    .disabled(!ble.isReady)
                }
                Section {
                    TextEditor(text: $customJSON)
                        .font(.system(.footnote, design: .monospaced))
                        .frame(minHeight: 140)
                    Button("Push app to device") {
                        Task { await state.pushCustom(customJSON) }
                    }
                    .disabled(!ble.isReady)
                } header: {
                    Text("Custom app (JSON)")
                } footer: {
                    Text("Apps: list (rows you can tap), text (paged), or status (key/value rows). Format in PROTOCOL.md.")
                }
            }
            .navigationTitle("Apps")
        }
    }
}

// MARK: - Books

struct BooksTab: View {
    @ObservedObject var state: AppState
    @ObservedObject var ble: BLEClient
    @State private var showImporter = false

    var body: some View {
        NavigationView {
            Form {
                Section {
                    Button("Send a book (.txt or .md)") { showImporter = true }
                        .disabled(!ble.isReady)
                    if let progress = state.sendProgress {
                        ProgressView(value: progress)
                    }
                } footer: {
                    Text("Books are stored on the X4's SD card and read with the phone off. Large files take a while over Bluetooth.")
                }
            }
            .navigationTitle("Books")
            .fileImporter(isPresented: $showImporter,
                          allowedContentTypes: [.plainText, .text, .data]) { result in
                if case .success(let url) = result {
                    Task { await state.sendBook(url) }
                }
            }
        }
    }
}

// MARK: - Settings

struct SettingsTab: View {
    @ObservedObject var state: AppState
    @ObservedObject var ble: BLEClient
    @AppStorage(BackendConfig.urlKey) private var backendURL = ""
    @AppStorage(BackendConfig.tokenKey) private var token = ""
    @AppStorage(StoreClient.urlKey) private var storeURL = ""
    @State private var ssid = ""
    @State private var password = ""  // deliberately never persisted
    @State private var openNetwork = false

    var body: some View {
        NavigationView {
            Form {
                Section {
                    TextField("https://your-store", text: $storeURL)
                        .keyboardType(.URL)
                        .textInputAutocapitalization(.never)
                        .autocorrectionDisabled()
                } header: {
                    Text("App store URL")
                }
                Section {
                    TextField("Network name (SSID)", text: $ssid)
                        .textInputAutocapitalization(.never)
                        .autocorrectionDisabled()
                    Toggle("Open network (no password)", isOn: $openNetwork)
                    if !openNetwork {
                        SecureField("Password (empty keeps the saved one)", text: $password)
                    }
                    Button("Send to X4") {
                        let pass: String? = openNetwork ? "" : (password.isEmpty ? nil : password)
                        let name = ssid
                        let store = storeURL.trimmingCharacters(in: .whitespacesAndNewlines)
                        password = ""
                        Task { await state.sendWifi(ssid: name, password: pass, store: store) }
                    }
                    .disabled(!ble.isReady || (ssid.isEmpty && storeURL.isEmpty))
                    Button("Forget Wi-Fi", role: .destructive) {
                        Task { await state.forgetWifi() }
                    }
                    .disabled(!ble.isReady)
                    if let saved = ble.hello?.wifi, !saved.isEmpty {
                        LabeledContent("Saved on X4", value: saved)
                    }
                    if let wifiState = state.wifiState {
                        Text(wifiState).font(.footnote)
                    }
                } header: {
                    Text("X4 Wi-Fi")
                } footer: {
                    Text("Also sends the store URL above to the X4.")
                }
                Section {
                    TextField("https://your-host/api", text: $backendURL)
                        .keyboardType(.URL)
                        .textInputAutocapitalization(.never)
                        .autocorrectionDisabled()
                    SecureField("Bearer token (optional)", text: $token)
                } header: {
                    Text("Your AI backend")
                } footer: {
                    Text("The app calls GET /channels, GET /channels/{id}/messages and POST /channels/{id}/messages. See BACKEND.md.")
                }
            }
            .navigationTitle("Settings")
        }
    }
}
