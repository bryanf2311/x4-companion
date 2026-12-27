import SwiftUI

struct ContentView: View {
    @StateObject private var ble = BLEClient()

    @State private var app = "status"
    @State private var title = ""
    @State private var bodyText = ""
    @State private var sentNote = ""

    var body: some View {
        NavigationView {
            Form {
                Section("X4 Pro") {
                    LabeledContent("Status", value: ble.status)
                    if ble.isReady {
                        Button("Disconnect", role: .destructive) { ble.disconnect() }
                    } else {
                        Button("Connect") { ble.connect() }
                    }
                }

                Section("Message") {
                    TextField("App id (e.g. status)", text: $app)
                        .textInputAutocapitalization(.never)
                        .autocorrectionDisabled()
                    TextField("Title", text: $title)
                    TextEditor(text: $bodyText)
                        .frame(minHeight: 120)
                }

                Section {
                    Button("Send to X4") { send() }
                        .disabled(!ble.isReady || title.isEmpty)
                    Button("Send demo") { sendDemo() }
                        .disabled(!ble.isReady)
                }

                if !sentNote.isEmpty || !ble.lastAck.isEmpty {
                    Section("Last result") {
                        if !sentNote.isEmpty { Text(sentNote) }
                        if !ble.lastAck.isEmpty {
                            Text(ble.lastAck).font(.footnote.monospaced())
                        }
                    }
                }
            }
            .navigationTitle("X4 Companion")
        }
    }

    private func send() {
        // Device limits: app <= 23 chars, title <= 39, body kept short for the panel.
        let message = PushMessage(
            app: String(app.trimmingCharacters(in: .whitespaces).prefix(23)),
            title: String(title.prefix(39)),
            body: String(bodyText.prefix(400))
        )
        sentNote = ble.send(message) ? "Sent “\(message.title)”" : "Not sent (not connected)"
    }

    private func sendDemo() {
        let stamp = Date().formatted(date: .omitted, time: .shortened)
        let message = PushMessage(
            app: "demo",
            title: "Hello from iPhone",
            body: "Sent at \(stamp). If you can read this, BLE push works."
        )
        sentNote = ble.send(message) ? "Sent demo" : "Not sent (not connected)"
    }
}
