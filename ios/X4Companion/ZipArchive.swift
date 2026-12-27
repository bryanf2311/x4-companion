import Foundation
#if canImport(Compression)
import Compression
#endif

/// Reads files out of a zip archive (an EPUB is one).
struct ZipArchive {
    private struct Entry {
        let method: Int
        let packed: Int
        let size: Int
        let offset: Int
    }

    /// No single file in a book needs more than this once unpacked.
    static let maxEntry = 32 * 1024 * 1024

    private let data: Data
    private var entries: [String: Entry] = [:]

    init?(_ source: Data) {
        data = source.startIndex == 0 ? source : Data(source)
        guard data.count >= 22 else { return nil }

        // The end record is last, followed only by a comment of at most 64 KB.
        var end = data.count - 22
        let floor = max(0, end - 65_535)
        while end >= floor && u32(end) != 0x0605_4B50 { end -= 1 }
        guard end >= floor, let count = u16(end + 10), var at = u32(end + 16) else { return nil }

        for _ in 0..<count {
            guard u32(at) == 0x0201_4B50, let method = u16(at + 10), let packed = u32(at + 20),
                  let size = u32(at + 24), let nameLength = u16(at + 28), let extra = u16(at + 30),
                  let comment = u16(at + 32), let offset = u32(at + 42),
                  at + 46 + nameLength <= data.count else { return nil }
            let name = String(decoding: data[(at + 46)..<(at + 46 + nameLength)], as: UTF8.self)
            entries[name] = Entry(method: method, packed: packed, size: size, offset: offset)
            at += 46 + nameLength + extra + comment
        }
    }

    func contains(_ name: String) -> Bool { entries[name] != nil }

    func file(_ name: String) -> Data? {
        guard let entry = entries[name], entry.size <= Self.maxEntry,
              u32(entry.offset) == 0x0403_4B50,
              let nameLength = u16(entry.offset + 26), let extra = u16(entry.offset + 28) else { return nil }
        let start = entry.offset + 30 + nameLength + extra
        guard start + entry.packed <= data.count else { return nil }
        let packed = Data(data[start..<(start + entry.packed)])
        switch entry.method {
        case 0: return packed
        case 8: return inflateRaw(packed, size: entry.size)
        default: return nil
        }
    }

    private func u16(_ at: Int) -> Int? {
        guard at >= 0, at + 2 <= data.count else { return nil }
        return Int(data[at]) | Int(data[at + 1]) << 8
    }

    private func u32(_ at: Int) -> Int? {
        guard let low = u16(at), let high = u16(at + 2) else { return nil }
        return low | high << 16
    }
}

#if canImport(Compression)
/// Unpacks a raw DEFLATE stream whose unpacked size is known.
func inflateRaw(_ packed: Data, size: Int) -> Data? {
    guard size > 0 else { return Data() }
    guard !packed.isEmpty else { return nil }
    var out = Data(count: size)
    let written = out.withUnsafeMutableBytes { (to: UnsafeMutableRawBufferPointer) -> Int in
        packed.withUnsafeBytes { (from: UnsafeRawBufferPointer) -> Int in
            guard let target = to.bindMemory(to: UInt8.self).baseAddress,
                  let source = from.bindMemory(to: UInt8.self).baseAddress else { return 0 }
            return compression_decode_buffer(target, size, source, packed.count, nil, COMPRESSION_ZLIB)
        }
    }
    return written == size ? out : nil
}
#endif
