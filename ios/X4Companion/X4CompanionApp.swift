import SwiftUI
import UIKit

/// Creates the app state (and with it the CoreBluetooth central) at launch, including
/// when iOS relaunches the app in the background to deliver a Bluetooth event.
final class AppDelegate: NSObject, UIApplicationDelegate {
    func application(_ application: UIApplication,
                     didFinishLaunchingWithOptions launchOptions: [UIApplication.LaunchOptionsKey: Any]?) -> Bool {
        _ = AppState.shared
        return true
    }
}

@main
struct X4CompanionApp: App {
    @UIApplicationDelegateAdaptor(AppDelegate.self) private var appDelegate

    var body: some Scene {
        WindowGroup {
            ContentView()
        }
    }
}
