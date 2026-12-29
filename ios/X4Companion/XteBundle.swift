import Foundation
import CryptoKit

/// The same public key as firmware/src/pubkey.h.
private let signingPublicKeyPEM = """
-----BEGIN PUBLIC KEY-----
MFkwEwYHKoZIzj0CAQYIKoZIzj0DAQcDQgAE49rbffJhkWl35AW0obivlTh5Oomb
WISP8MvBkjxrDb75TjnlDrp06+IJELO2WtU+M9tnvhXOPteoysNFrIZQBQ==
-----END PUBLIC KEY-----
"""

enum XteError: LocalizedError {
    case invalid(String)

    var errorDescription: String? {
        switch self {
        case .invalid(let reason): return "bad app bundle: \(reason)"
        }
    }
}

struct AppManifest: Decodable {
    let id: String
    let name: String
    let version: String
    let type: String
    let description: String?
    let permissions: [String]?
    let secrets: [AppSecret]?
}

/// A verified `.xte` bundle: a STORED zip followed by its signature.
struct XteBundle {
    static let maxSize = 10 * 1024 * 1024

    let manifest: AppManifest
    let phoneScript: String?
    /// icon.bin: width and height (uint16 each), then 1-bit rows.
    let icon: Data?

    init(data: Data) throws {
        let bytes = [UInt8](data)
        guard bytes.count <= Self.maxSize else { throw XteError.invalid("too large") }
        guard bytes.count > 6, Array(bytes.suffix(4)) == Array("XTE1".utf8) else {
            throw XteError.invalid("missing signature trailer")
        }
        let signatureLength = Int(bytes[bytes.count - 6]) | Int(bytes[bytes.count - 5]) << 8
        let zipLength = bytes.count - 6 - signatureLength
        guard signatureLength > 0, zipLength > 0 else { throw XteError.invalid("bad signature length") }

        let zip = Array(bytes[0..<zipLength])
        let signature = Data(bytes[zipLength..<(zipLength + signatureLength)])
        let key = try P256.Signing.PublicKey(pemRepresentation: signingPublicKeyPEM)
        guard let parsed = try? P256.Signing.ECDSASignature(derRepresentation: signature),
              key.isValidSignature(parsed, for: Data(zip)) else {
            throw XteError.invalid("signature check failed")
        }

        let entries = try Self.storedEntries(zip)
        guard let manifestData = entries["manifest.json"] else { throw XteError.invalid("no manifest.json") }
        manifest = try JSONDecoder().decode(AppManifest.self, from: manifestData)
        guard Self.validID(manifest.id) else { throw XteError.invalid("bad app id") }
        icon = entries["icon.bin"]
        phoneScript = entries["phone.js"].flatMap { String(data: $0, encoding: .utf8) }
    }

    static func validID(_ id: String) -> Bool {
        let allowed = Set("abcdefghijklmnopqrstuvwxyz0123456789-")
        return !id.isEmpty && id.count <= 23 && id.allSatisfy { allowed.contains($0) }
    }

    /// Reads a zip whose entries are all uncompressed, via its central directory.
    private static func storedEntries(_ z: [UInt8]) throws -> [String: Data] {
        func u16(_ at: Int) throws -> Int {
            guard at >= 0, at + 2 <= z.count else { throw XteError.invalid("truncated zip") }
            return Int(z[at]) | Int(z[at + 1]) << 8
        }
        func u32(_ at: Int) throws -> Int {
            let low = try u16(at)
            let high = try u16(at + 2)
            return low | high << 16
        }

        var end = z.count - 22
        while end >= 0 {
            if try u32(end) == 0x0605_4B50 { break }
            end -= 1
        }
        guard end >= 0 else { throw XteError.invalid("not a zip") }

        let count = try u16(end + 10)
        var at = try u32(end + 16)
        var entries: [String: Data] = [:]
        for _ in 0..<count {
            guard try u32(at) == 0x0201_4B50 else { throw XteError.invalid("bad zip directory") }
            let method = try u16(at + 10)
            let size = try u32(at + 20)
            let nameLength = try u16(at + 28)
            let extraLength = try u16(at + 30)
            let commentLength = try u16(at + 32)
            let local = try u32(at + 42)
            guard method == 0 else { throw XteError.invalid("compressed entry") }
            guard at + 46 + nameLength <= z.count else { throw XteError.invalid("truncated zip") }
            let name = String(decoding: z[(at + 46)..<(at + 46 + nameLength)], as: UTF8.self)

            guard try u32(local) == 0x0403_4B50 else { throw XteError.invalid("bad zip entry") }
            let localNameLength = try u16(local + 26)
            let localExtraLength = try u16(local + 28)
            let start = local + 30 + localNameLength + localExtraLength
            guard start + size <= z.count else { throw XteError.invalid("truncated entry") }
            entries[name] = Data(z[start..<(start + size)])
            at += 46 + nameLength + extraLength + commentLength
        }
        return entries
    }
}
