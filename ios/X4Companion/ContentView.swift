import SwiftUI
import UniformTypeIdentifiers

struct ContentView: View {
    @StateObject private var state = AppState()

    var body: some View {
        TabView {
            DeviceTab(state: state, ble: state.ble)
                .tabItem { Label("Device", systemImage: "antenna.radiowaves.left.and.right") }
            AppsTab(state: state, ble: state.ble)
                .tabItem { Label("Apps", systemImage: "square.grid.2x2") }
            BooksTab(state: state, ble: state.ble)
                .tabItem { Label("Books", systemImage: "books.vertical") }
            SettingsTab()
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
                    if ble.isReady {
                        Button("Disconnect", role: .destructive) { ble.disconnect() }
                    } else {
                        Button("Connect") { state.connect() }
                    }
                    if !ble.deviceInfo.isEmpty {
                        Text(ble.deviceInfo).font(.footnote)
                    }
                }
                Section("Activity") {
                    if state.log.isEmpty {
                        Text("Nothing yet.").foregroundStyle(.secondary)
                    }
                    ForEach(state.log, id: \.self) { line in
                        Text(line).font(.caption.monospaced())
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
    @AppStorage(BackendConfig.urlKey) private var backendURL = ""
    @AppStorage(BackendConfig.tokenKey) private var token = ""

    var body: some View {
        NavigationView {
            Form {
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
