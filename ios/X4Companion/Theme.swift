import SwiftUI
import UIKit

/// The look: the X4's own black-on-paper language, with one cobalt accent for links and progress.
enum Theme {
    static let paper = dynamic(0xE9ECED, 0x0D1012)
    static let card = dynamic(0xFAFBFB, 0x181C1F)
    static let ink = dynamic(0x12171A, 0xEEF1F1)
    static let muted = dynamic(0x5A656A, 0x9BA6AB)
    static let line = dynamic(0xD3D9DB, 0x2C3337)
    static let cobalt = dynamic(0x2446D8, 0x91A5FF)
    static let good = dynamic(0x1B7F4F, 0x5CCB94)
    static let bad = dynamic(0xB3261E, 0xFF8A80)

    // The e-ink panel looks the same in light and dark mode.
    static let panel = Color(hex: 0xDFE3E0)
    static let panelInk = Color(hex: 0x1A1E1D)

    static let corner: CGFloat = 20

    private static func dynamic(_ light: UInt32, _ dark: UInt32) -> Color {
        Color(UIColor { $0.userInterfaceStyle == .dark ? UIColor(hex: dark) : UIColor(hex: light) })
    }
}

extension UIColor {
    convenience init(hex: UInt32) {
        self.init(red: CGFloat(hex >> 16 & 0xFF) / 255, green: CGFloat(hex >> 8 & 0xFF) / 255,
                  blue: CGFloat(hex & 0xFF) / 255, alpha: 1)
    }
}

extension Color {
    init(hex: UInt32) { self.init(UIColor(hex: hex)) }
}

extension View {
    /// A page: paper behind a scroll view, with room at the sides.
    func page() -> some View {
        self.frame(maxWidth: .infinity, maxHeight: .infinity)
            .background(Theme.paper.ignoresSafeArea())
    }

    func card(padding: CGFloat = 18) -> some View {
        self.padding(padding)
            .frame(maxWidth: .infinity, alignment: .leading)
            .background(Theme.card, in: RoundedRectangle(cornerRadius: Theme.corner, style: .continuous))
    }
}

struct SectionTitle: View {
    let text: String
    init(_ text: String) { self.text = text }

    var body: some View {
        Text(text)
            .font(.title3.weight(.bold))
            .foregroundStyle(Theme.ink)
            .frame(maxWidth: .infinity, alignment: .leading)
            .accessibilityAddTraits(.isHeader)
    }
}

/// The main action on a page: solid ink, like a selected row on the X4.
struct InkButtonStyle: ButtonStyle {
    @Environment(\.isEnabled) private var enabled

    func makeBody(configuration: Configuration) -> some View {
        configuration.label
            .font(.body.weight(.semibold))
            .foregroundStyle(Theme.paper)
            .frame(maxWidth: .infinity, minHeight: 50)
            .background(Theme.ink, in: RoundedRectangle(cornerRadius: 14, style: .continuous))
            .opacity(enabled ? (configuration.isPressed ? 0.7 : 1) : 0.3)
    }
}

/// A secondary action: an outline, like an unselected row on the X4.
struct OutlineButtonStyle: ButtonStyle {
    var tint = Theme.ink
    @Environment(\.isEnabled) private var enabled

    func makeBody(configuration: Configuration) -> some View {
        configuration.label
            .font(.body.weight(.semibold))
            .foregroundStyle(tint)
            .frame(maxWidth: .infinity, minHeight: 50)
            .contentShape(RoundedRectangle(cornerRadius: 14, style: .continuous))
            .overlay(RoundedRectangle(cornerRadius: 14, style: .continuous).strokeBorder(tint, lineWidth: 1.5))
            .opacity(enabled ? (configuration.isPressed ? 0.5 : 1) : 0.3)
    }
}

/// Progress of something being sent to the X4.
struct TransferBar: View {
    let label: String
    let value: Double

    var body: some View {
        VStack(alignment: .leading, spacing: 8) {
            HStack {
                Text(label)
                Spacer()
                Text("\(Int(value * 100))%").monospacedDigit()
            }
            .font(.subheadline.weight(.medium))
            .foregroundStyle(Theme.ink)
            ProgressView(value: min(max(value, 0), 1)).tint(Theme.cobalt)
            Text("Keep the X4 awake and nearby.")
                .font(.footnote).foregroundStyle(Theme.muted)
        }
    }
}

/// Decodes the X4's 1-bit image format (see APPS.md) into a template image.
enum EinkBitmap {
    static func image(_ data: Data) -> UIImage? {
        let b = [UInt8](data)
        guard b.count > 4 else { return nil }
        let width = Int(b[0]) | Int(b[1]) << 8
        let height = Int(b[2]) | Int(b[3]) << 8
        let row = (width + 7) / 8
        guard width > 0, height > 0, width <= 480, height <= 800, b.count >= 4 + row * height else { return nil }
        var pixels = [UInt8](repeating: 0, count: width * height * 4)
        for y in 0..<height {
            for x in 0..<width where b[4 + y * row + x / 8] & (0x80 >> UInt8(x % 8)) != 0 {
                pixels[(y * width + x) * 4 + 3] = 255
            }
        }
        guard let provider = CGDataProvider(data: Data(pixels) as CFData),
              let image = CGImage(width: width, height: height, bitsPerComponent: 8, bitsPerPixel: 32,
                                  bytesPerRow: width * 4, space: CGColorSpaceCreateDeviceRGB(),
                                  bitmapInfo: CGBitmapInfo(rawValue: CGImageAlphaInfo.premultipliedLast.rawValue),
                                  provider: provider, decode: nil, shouldInterpolate: false,
                                  intent: .defaultIntent) else { return nil }
        return UIImage(cgImage: image).withRenderingMode(.alwaysTemplate)
    }
}

/// An app's own icon, drawn as the X4 draws it: white pixels on an ink tile.
struct AppIcon: View {
    let name: String
    let icon: UIImage?
    var size: CGFloat = 56

    var body: some View {
        RoundedRectangle(cornerRadius: size * 0.24, style: .continuous)
            .fill(Theme.panelInk)
            .overlay {
                if let icon {
                    Image(uiImage: icon)
                        .resizable()
                        .interpolation(size < 40 ? .high : .none)
                        .padding(size * 0.1)
                        .foregroundStyle(Theme.panel)
                } else {
                    Text(name.prefix(1).uppercased())
                        .font(.system(size: size * 0.5, weight: .bold))
                        .foregroundStyle(Theme.panel)
                }
            }
            .overlay(RoundedRectangle(cornerRadius: size * 0.24, style: .continuous)
                .strokeBorder(Theme.line.opacity(0.6), lineWidth: 0.5))
            .frame(width: size, height: size)
            .accessibilityHidden(true)
    }
}
