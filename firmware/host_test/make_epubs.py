"""Writes the small books the simulator opens: python3 make_epubs.py <dir>."""
import os
import struct
import sys
import zipfile
import zlib

OUT = sys.argv[1]
os.makedirs(OUT, exist_ok=True)


def png(w, h):
    def chunk(kind, data):
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))
    rows = b"".join(b"\0" + bytes((x * 255 // w) for x in range(w)) for _ in range(h))
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 0, 0, 0, 0))
            + chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b""))


def page(body):
    return ('<?xml version="1.0" encoding="utf-8"?><html xmlns="http://www.w3.org/1999/xhtml">'
            '<head><title>t</title><link rel="stylesheet" href="s.css"/></head><body>' + body + "</body></html>")


PROSE = ("It was a <b>bold</b> morning and the <i>quiet</i> river ran on \u2014 \u201cnobody\u201d minded the "
         "extraordinarily complicated circumstances, although everyone remembered them afterwards. ")
FIRST = ('<h1>The River</h1>' + "".join(f"<p>{n}. {PROSE * 2}</p>" for n in range(1, 13))
         + '<p class="c">centred by the style sheet</p><p><img src="bars.png" alt=""/></p><svg xmlns="http://www.w3.org/2000/svg" xmlns:xlink="http://www.w3.org/1999/xlink"><image width="200" height="80" xlink:href="bars.png"/></svg>')


def book(name, chapters, extra=()):
    with zipfile.ZipFile(os.path.join(OUT, name), "w", zipfile.ZIP_DEFLATED) as z:
        z.writestr("mimetype", "application/epub+zip", compress_type=zipfile.ZIP_STORED)
        z.writestr("META-INF/container.xml",
                   '<?xml version="1.0"?><container version="1.0" xmlns="urn:oasis:names:tc:opendocument:xmlns:container">'
                   '<rootfiles><rootfile full-path="O/c.opf" media-type="application/oebps-package+xml"/></rootfiles></container>')
        items = "".join(f'<item id="c{i}" href="c{i}.xhtml" media-type="application/xhtml+xml"/>' for i in range(len(chapters)))
        refs = "".join(f'<itemref idref="c{i}"/>' for i in range(len(chapters)))
        z.writestr("O/c.opf",
                   '<?xml version="1.0"?><package xmlns="http://www.idpf.org/2007/opf" version="3.0" unique-identifier="u">'
                   '<metadata xmlns:dc="http://purl.org/dc/elements/1.1/"><dc:identifier id="u">x</dc:identifier>'
                   f'<dc:title>A Test Book</dc:title><dc:language>en</dc:language></metadata><manifest>{items}'
                   '<item id="nav" href="nav.xhtml" media-type="application/xhtml+xml" properties="nav"/>'
                   '<item id="s" href="s.css" media-type="text/css"/><item id="p" href="bars.png" media-type="image/png"/>'
                   f'</manifest><spine>{refs}</spine></package>')
        links = "".join(f'<li><a href="c{i}.xhtml">Chapter {i + 1}</a></li>' for i in (0, len(chapters) - 1))
        z.writestr("O/nav.xhtml", '<?xml version="1.0"?><html xmlns="http://www.w3.org/1999/xhtml" '
                   f'xmlns:epub="http://www.idpf.org/2007/ops"><body><nav epub:type="toc"><ol>{links}</ol></nav></body></html>')
        z.writestr("O/s.css", ".c { text-align: center; font-style: italic }")
        z.writestr("O/bars.png", png(200, 80))
        for i, body in enumerate(chapters):
            z.writestr(f"O/c{i}.xhtml", page(body) if not body.startswith("RAW") else body[3:])
        for path, data in extra:
            z.writestr(path, data)


book("good.epub", [FIRST, "", "<h2>Second</h2><p>The end of the book.</p>"])
book("torn.epub", ["<p>Before.</p>", "RAW<<<not xml", "<p>After.</p>"])
book("drm.epub", ["<p>secret</p>"], [("META-INF/encryption.xml",
     '<?xml version="1.0"?><encryption xmlns="urn:oasis:names:tc:opendocument:xmlns:container" '
     'xmlns:e="http://www.w3.org/2001/04/xmlenc#"><e:EncryptedData>'
     '<e:EncryptionMethod Algorithm="http://www.w3.org/2001/04/xmlenc#aes128-cbc"/>'
     '<e:CipherData><e:CipherReference URI="O/c0.xhtml"/></e:CipherData></e:EncryptedData></encryption>')])
with open(os.path.join(OUT, "junk.epub"), "wb") as f:
    f.write(bytes(range(256)) * 20)
