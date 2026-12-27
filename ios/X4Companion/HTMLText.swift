import Foundation

/// One paragraph or heading of a book.
struct TextBlock: Equatable {
    /// 0 for a paragraph, 1 to 6 for a heading.
    let level: Int
    let text: String
}

/// Turns a chapter's XHTML into plain paragraphs and headings. Tolerates broken markup.
enum HTMLText {
    private static let blockTags: Set<String> = [
        "p", "div", "section", "article", "aside", "header", "footer", "main", "nav", "figure", "figcaption",
        "blockquote", "ul", "ol", "li", "dl", "dt", "dd", "table", "tr", "caption", "pre", "hr", "body",
        "h1", "h2", "h3", "h4", "h5", "h6",
    ]
    private static let skippedTags: Set<String> = ["head", "script", "style", "svg", "math", "template"]

    static func blocks(_ html: String) -> [TextBlock] {
        let s = Array(html.unicodeScalars)
        var out: [TextBlock] = []
        var text = String.UnicodeScalarView()
        var level = 0
        var pendingSpace = false
        var bullet = false
        var i = 0

        func flush() {
            let line = String(text).trimmingCharacters(in: .whitespacesAndNewlines)
            text = String.UnicodeScalarView()
            pendingSpace = false
            guard !line.isEmpty else { return }
            out.append(TextBlock(level: level, text: bullet ? "• " + line : line))
            bullet = false
        }
        func add(_ c: Unicode.Scalar) {
            switch c {
            case " ", "\t", "\n", "\r":
                pendingSpace = true
            case "\u{AD}", "\u{200B}", "\u{FEFF}", "\u{2060}":
                break  // invisible
            default:
                if pendingSpace && !text.isEmpty && text.last != "\n" { text.append(" ") }
                pendingSpace = false
                text.append(c)
            }
        }
        /// The index after the next `needle`, or the end.
        func skip(past needle: String, from start: Int) -> Int {
            let n = Array(needle.unicodeScalars)
            var at = start
            while at + n.count <= s.count {
                if s[at] == n[0] && Array(s[at..<(at + n.count)]) == n { return at + n.count }
                at += 1
            }
            return s.count
        }

        while i < s.count {
            let c = s[i]
            if c == "&" {
                if let (value, next) = entity(s, i) {
                    for scalar in value.unicodeScalars { add(scalar) }
                    i = next
                } else {
                    add(c)
                    i += 1
                }
                continue
            }
            guard c == "<", i + 1 < s.count, isTagStart(s[i + 1]) else {
                add(c)
                i += 1
                continue
            }
            if s[i + 1] == "!" {
                if i + 3 < s.count, s[i + 2] == "-", s[i + 3] == "-" {
                    i = skip(past: "-->", from: i + 4)
                } else {
                    i = skip(past: ">", from: i)
                }
                continue
            }

            let closing = s[i + 1] == "/"
            var at = i + (closing ? 2 : 1)
            var name = ""
            while at < s.count, s[at] != ">", s[at] != "/", !s[at].properties.isWhitespace {
                name.unicodeScalars.append(s[at])
                at += 1
            }
            name = name.lowercased()
            if let colon = name.lastIndex(of: ":") { name = String(name[name.index(after: colon)...]) }
            // Attribute values may contain ">".
            var quote: Unicode.Scalar?
            var last: Unicode.Scalar = " "
            while at < s.count {
                let ch = s[at]
                if let q = quote {
                    if ch == q { quote = nil }
                } else if ch == "\"" || ch == "'" {
                    quote = ch
                } else if ch == ">" {
                    break
                }
                last = ch
                at += 1
            }
            i = min(at + 1, s.count)

            if skippedTags.contains(name) {
                if !closing && last != "/" { i = skipElement(s, name, from: i) }
                continue
            }
            if name == "br" {
                pendingSpace = false
                if !text.isEmpty { text.append("\n") }
            } else if name == "td" || name == "th" {
                pendingSpace = true
            } else if blockTags.contains(name) {
                flush()
                if name.count == 2, name.first == "h", let n = Int(name.dropFirst()) {
                    level = closing ? 0 : n
                }
                if name == "li" { bullet = !closing }
            }
        }
        flush()
        return out
    }

    private static func isTagStart(_ c: Unicode.Scalar) -> Bool {
        c == "/" || c == "!" || c == "?" || (c.isASCII && c.properties.isAlphabetic)
    }

    /// The index after `</name ...>`.
    private static func skipElement(_ s: [Unicode.Scalar], _ name: String, from start: Int) -> Int {
        let n = Array(name.unicodeScalars)
        var at = start
        while at + 2 + n.count <= s.count {
            if s[at] == "<", s[at + 1] == "/" {
                let end = at + 2 + n.count
                let found = String(String.UnicodeScalarView(s[(at + 2)..<end])).lowercased()
                if found == name {
                    var close = end
                    while close < s.count, s[close] != ">" { close += 1 }
                    return min(close + 1, s.count)
                }
            }
            at += 1
        }
        return s.count
    }

    /// Decodes the entity at `start` ("&"). Returns its text and the index after ";".
    private static func entity(_ s: [Unicode.Scalar], _ start: Int) -> (String, Int)? {
        var end = start + 1
        while end < s.count, end - start <= 10, s[end] != ";" { end += 1 }
        guard end < s.count, s[end] == ";", end > start + 1 else { return nil }
        let name = String(String.UnicodeScalarView(s[(start + 1)..<end]))
        if name.hasPrefix("#") {
            let digits = name.dropFirst()
            let hex = digits.first == "x" || digits.first == "X"
            guard let value = hex ? UInt32(digits.dropFirst(), radix: 16) : UInt32(digits),
                  let scalar = Unicode.Scalar(value) else { return nil }
            return (scalar == "\u{A0}" ? " " : String(Character(scalar)), end + 1)
        }
        return named[name].map { ($0, end + 1) }
    }

    private static let named: [String: String] = [
        "amp": "&", "lt": "<", "gt": ">", "quot": "\"", "apos": "'", "nbsp": " ", "ensp": " ", "emsp": " ",
        "thinsp": " ", "shy": "", "zwnj": "", "zwj": "", "mdash": "—", "ndash": "–", "minus": "−",
        "lsquo": "‘", "rsquo": "’", "sbquo": "‚", "ldquo": "“", "rdquo": "”", "bdquo": "„",
        "laquo": "«", "raquo": "»", "lsaquo": "‹", "rsaquo": "›", "hellip": "…", "bull": "•", "middot": "·",
        "dagger": "†", "Dagger": "‡", "prime": "′", "Prime": "″", "copy": "©", "reg": "®", "trade": "™",
        "deg": "°", "sect": "§", "para": "¶", "euro": "€", "pound": "£", "yen": "¥", "cent": "¢",
        "times": "×", "divide": "÷", "plusmn": "±", "frac12": "½", "frac14": "¼", "frac34": "¾",
        "sup1": "¹", "sup2": "²", "sup3": "³", "ordf": "ª", "ordm": "º", "iexcl": "¡", "iquest": "¿",
        "Agrave": "À", "Aacute": "Á", "Acirc": "Â", "Atilde": "Ã", "Auml": "Ä", "Aring": "Å", "AElig": "Æ",
        "Ccedil": "Ç", "Egrave": "È", "Eacute": "É", "Ecirc": "Ê", "Euml": "Ë", "Igrave": "Ì", "Iacute": "Í",
        "Icirc": "Î", "Iuml": "Ï", "ETH": "Ð", "Ntilde": "Ñ", "Ograve": "Ò", "Oacute": "Ó", "Ocirc": "Ô",
        "Otilde": "Õ", "Ouml": "Ö", "Oslash": "Ø", "Ugrave": "Ù", "Uacute": "Ú", "Ucirc": "Û", "Uuml": "Ü",
        "Yacute": "Ý", "THORN": "Þ", "szlig": "ß", "agrave": "à", "aacute": "á", "acirc": "â", "atilde": "ã",
        "auml": "ä", "aring": "å", "aelig": "æ", "ccedil": "ç", "egrave": "è", "eacute": "é", "ecirc": "ê",
        "euml": "ë", "igrave": "ì", "iacute": "í", "icirc": "î", "iuml": "ï", "eth": "ð", "ntilde": "ñ",
        "ograve": "ò", "oacute": "ó", "ocirc": "ô", "otilde": "õ", "ouml": "ö", "oslash": "ø", "ugrave": "ù",
        "uacute": "ú", "ucirc": "û", "uuml": "ü", "yacute": "ý", "thorn": "þ", "yuml": "ÿ", "OElig": "Œ",
        "oelig": "œ", "Scaron": "Š", "scaron": "š", "Yuml": "Ÿ",
    ]
}
