import CoreLocation
import SwiftUI

/// What the iPhone keeps for the X4's home screen and hands over when they connect:
/// the brief code, a weather town and the time.
enum DashStore {
    private static let owner = "_dashboard"  // not a possible app id
    private static let townKey = "x4.dash.town"
    private static let townPendingKey = "x4.dash.townPending"
    private static let clearedKey = "x4.dash.codeCleared"

    struct Town: Codable, Equatable {
        let name: String
        let lat: Double
        let lon: Double
    }

    static var code: String? { AppSecrets.get(app: owner, key: "code") }

    /// The 20 letters of a brief code, or nil if `text` is not one.
    static func normalize(_ text: String) -> String? {
        let letters = text.lowercased().filter { !$0.isWhitespace && $0 != "-" }
        guard letters.count == 20, letters.allSatisfy({ $0.isASCII && $0.isLetter }) else { return nil }
        return letters
    }

    static func saveCode(_ code: String) -> Bool {
        UserDefaults.standard.set(false, forKey: clearedKey)
        return AppSecrets.set(app: owner, key: "code", value: code)
    }

    static func removeCode() {
        AppSecrets.remove(app: owner, keys: ["code"])
        UserDefaults.standard.set(true, forKey: clearedKey)
    }

    static var town: Town? {
        UserDefaults.standard.data(forKey: townKey).flatMap { try? JSONDecoder().decode(Town.self, from: $0) }
    }

    static func saveTown(_ town: Town) {
        UserDefaults.standard.set(try? JSONEncoder().encode(town), forKey: townKey)
        UserDefaults.standard.set(true, forKey: townPendingKey)
    }

    /// The message for the X4. The town goes only when it was changed here, so one
    /// typed on the X4 is not overwritten.
    static func message() -> [String: Any] {
        var message: [String: Any] = [
            "t": "dash",
            "time": Int(Date().timeIntervalSince1970),
            "offset": TimeZone.current.secondsFromGMT(),
        ]
        if let code {
            message["code"] = code
        } else if UserDefaults.standard.bool(forKey: clearedKey) {
            message["code"] = ""
        }
        if UserDefaults.standard.bool(forKey: townPendingKey), let town {
            message["town"] = ["name": town.name, "lat": town.lat, "lon": town.lon]
        }
        return message
    }

    static func delivered(_ message: [String: Any]) {
        if message["code"] as? String == "" { UserDefaults.standard.set(false, forKey: clearedKey) }
        if message["town"] != nil { UserDefaults.standard.set(false, forKey: townPendingKey) }
    }
}

/// Finds a town, from a name or from where the iPhone is. Only a position rounded
/// to about a kilometre is kept.
@MainActor
final class TownFinder: NSObject, ObservableObject, CLLocationManagerDelegate {
    @Published private(set) var busy = false
    private let manager = CLLocationManager()
    private var waiting: CheckedContinuation<CLLocation?, Never>?

    struct NotFound: LocalizedError {
        let errorDescription: String?
    }

    override init() {
        super.init()
        manager.delegate = self
        manager.desiredAccuracy = kCLLocationAccuracyKilometer
    }

    func named(_ text: String) async throws -> DashStore.Town {
        busy = true
        defer { busy = false }
        let places = try? await CLGeocoder().geocodeAddressString(text)
        guard let place = places?.first, let location = place.location else {
            throw NotFound(errorDescription: "No town by that name was found.")
        }
        return town(place, location, fallback: text)
    }

    func here() async throws -> DashStore.Town {
        busy = true
        defer { busy = false }
        if manager.authorizationStatus == .denied || manager.authorizationStatus == .restricted {
            throw NotFound(errorDescription: "Allow location for X4 Companion in the iPhone's Settings, or type a town.")
        }
        guard let location = await locate() else {
            throw NotFound(errorDescription: "The iPhone could not find where it is.")
        }
        guard let place = try? await CLGeocoder().reverseGeocodeLocation(location).first else {
            throw NotFound(errorDescription: "The iPhone could not name this place.")
        }
        return town(place, location, fallback: "Here")
    }

    private func locate() async -> CLLocation? {
        guard waiting == nil else { return nil }
        return await withCheckedContinuation { (next: CheckedContinuation<CLLocation?, Never>) in
            waiting = next
            if manager.authorizationStatus == .notDetermined {
                manager.requestWhenInUseAuthorization()
            } else {
                manager.requestLocation()
            }
        }
    }

    private func town(_ place: CLPlacemark, _ location: CLLocation, fallback: String) -> DashStore.Town {
        let name = [place.locality ?? place.name, place.administrativeArea]
            .compactMap { $0 }.joined(separator: ", ")
        func rounded(_ value: Double) -> Double { (value * 100).rounded() / 100 }
        return DashStore.Town(name: name.isEmpty ? fallback : name,
                              lat: rounded(location.coordinate.latitude),
                              lon: rounded(location.coordinate.longitude))
    }

    private func finish(_ location: CLLocation?) {
        waiting?.resume(returning: location)
        waiting = nil
    }

    nonisolated func locationManagerDidChangeAuthorization(_ manager: CLLocationManager) {
        let status = manager.authorizationStatus
        Task { @MainActor in
            guard self.waiting != nil else { return }
            if status == .authorizedWhenInUse || status == .authorizedAlways {
                self.manager.requestLocation()
            } else if status != .notDetermined {
                self.finish(nil)
            }
        }
    }

    nonisolated func locationManager(_ manager: CLLocationManager, didUpdateLocations locations: [CLLocation]) {
        let location = locations.last
        Task { @MainActor in self.finish(location) }
    }

    nonisolated func locationManager(_ manager: CLLocationManager, didFailWithError error: Error) {
        Task { @MainActor in self.finish(nil) }
    }
}

struct DashboardPage: View {
    @EnvironmentObject private var state: AppState
    @ObservedObject var ble: BLEClient
    @StateObject private var finder = TownFinder()
    @State private var codeText = ""
    @State private var townText = ""
    @State private var hasCode = DashStore.code != nil
    @State private var town = DashStore.town
    @State private var problem: String?

    var body: some View {
        Form {
            if !supported {
                Section {
                    Text("Update the X4 to firmware 0.4.0 to use the dashboard.")
                        .foregroundStyle(Theme.muted)
                }
            }
            Section {
                if hasCode {
                    LabeledContent("Brief code", value: "Saved")
                    Button("Remove code", role: .destructive) {
                        DashStore.removeCode()
                        hasCode = false
                        sync()
                    }
                } else {
                    TextField("20-letter code", text: $codeText)
                        .font(.body.monospaced())
                        .textInputAutocapitalization(.never)
                        .autocorrectionDisabled()
                        .submitLabel(.done)
                        .onSubmit(saveCode)
                    Button("Save code", action: saveCode).disabled(DashStore.normalize(codeText) == nil)
                }
            } header: {
                Text("Morning brief")
            } footer: {
                Text("The code unlocks your private brief. It is kept in the iPhone's Keychain and passed to your X4.")
            }
            Section {
                if let shown = town?.name ?? ble.hello?.town, !shown.isEmpty {
                    LabeledContent("Town", value: shown)
                }
                Button("Use my location") { find { try await finder.here() } }
                    .disabled(finder.busy)
                TextField("Or type a town", text: $townText)
                    .autocorrectionDisabled()
                    .submitLabel(.search)
                    .onSubmit {
                        let wanted = townText.trimmingCharacters(in: .whitespaces)
                        if !wanted.isEmpty { find { try await finder.named(wanted) } }
                    }
                if finder.busy { ProgressView() }
                if let problem {
                    Text(problem).font(.footnote).foregroundStyle(Theme.bad)
                }
            } header: {
                Text("Weather")
            } footer: {
                Text("The X4 fetches the forecast from open-meteo.com. Only the town's approximate position is used. Change units on the X4.")
            }
        }
        .scrollContentBackground(.hidden)
        .background(Theme.paper.ignoresSafeArea())
        .navigationTitle("Dashboard")
        .navigationBarTitleDisplayMode(.inline)
    }

    /// True until a connected X4 says it runs something older.
    private var supported: Bool {
        guard let fw = ble.hello?.fw else { return true }
        return fw.compare("0.4.0", options: .numeric) != .orderedAscending
    }

    private func saveCode() {
        guard let code = DashStore.normalize(codeText) else { return }
        guard DashStore.saveCode(code) else {
            problem = "The code could not be saved."
            return
        }
        codeText = ""
        hasCode = true
        sync()
    }

    private func find(_ look: @escaping () async throws -> DashStore.Town) {
        problem = nil
        Task {
            do {
                let found = try await look()
                DashStore.saveTown(found)
                town = found
                townText = ""
                sync()
            } catch {
                problem = error.localizedDescription
            }
        }
    }

    private func sync() {
        Task { await state.syncDashboard() }
    }
}
