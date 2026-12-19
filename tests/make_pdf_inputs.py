#!/usr/bin/env python3
"""Generates the small hand-made PDF test inputs in tests/input (pdf_*.pdf).

Each file covers one case of the PDF format (formats/pdf.cpp): what gets rewritten and what must pass through
unchanged. Deterministic: no timestamps, no random IDs. Run from anywhere: python3 tests/make_pdf_inputs.py
"""
import base64
import os
import struct
import zlib

OUT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "input")

# A 24x16 CMYK JPEG with an Adobe APP14 segment (made with Pillow): dropping or changing that segment inverts colors.
CMYK_JPEG = base64.b64decode(
    "/9j/7gAOQWRvYmUAZAAAAAAA/9sAQwADAgIDAgIDAwMDBAMDBAUIBQUEBAUKBwcGCAwKDAwLCgsLDQ4SEA0OEQ4LCxAWEBETFBUV"
    "FQwPFxgWFBgSFBUU/8AAFAgAEAAYBEMRAE0RAFkRAEsRAP/EAB8AAAEFAQEBAQEBAAAAAAAAAAABAgMEBQYHCAkKC//EALUQAAIB"
    "AwMCBAMFBQQEAAABfQECAwAEEQUSITFBBhNRYQcicRQygZGhCCNCscEVUtHwJDNicoIJChYXGBkaJSYnKCkqNDU2Nzg5OkNERUZH"
    "SElKU1RVVldYWVpjZGVmZ2hpanN0dXZ3eHl6g4SFhoeIiYqSk5SVlpeYmZqio6Slpqeoqaqys7S1tre4ubrCw8TFxsfIycrS09TV"
    "1tfY2drh4uPk5ebn6Onq8fLz9PX29/j5+v/aAA4EQwBNAFkASwAAPwD71+Lf/Lb8a+x/+Gif+nr/AMer9MvEHiD+yt3zYxX3RXxV"
    "8W/+W340f8NE/wDT1/49XmniD40/2Vu/f4x70V8VfFv/AJbfjR/w0T/09f8Aj1ea+IP2sv7K3f6ZjH+1RX7VfFv/AJbfjX5f/wDD"
    "RP8A09f+PV6V8afEH9lef82MZor4q+Lf/Lb8aP8Ahon/AKev/Hq+CvjT8af7K8/9/jGe9FfFXxb/AOW340f8NE/9PX/j1cT8Ov2f"
    "fiX+0DZya9qV/wD8K68GHaYtV1i0ka4vkeEyJLaWx2edEcxfvGdEIkyjSFGUFf/Z"
)

PAGE_TEXT = b"BT /F1 24 Tf 72 720 Td (Hello, Leanify!) Tj ET\n" * 20


def page_objects(content, content_dict=b"", extra_root=b""):
    """Catalog 1, Pages 2, Page 3, font 4, content 5 (as (num, body) pairs, bodies without 'obj')."""
    return [
        (1, b"<< /Type /Catalog /Pages 2 0 R " + extra_root + b">>"),
        (2, b"<< /Type /Pages /Kids [ 3 0 R ] /Count 1 >>"),
        (3, b"<< /Type /Page /Parent 2 0 R /MediaBox [ 0 0 612 792 ] /Resources << /Font << /F1 4 0 R >> >> "
            b"/Contents 5 0 R >>"),
        (4, b"<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>"),
        (5, stream(content, content_dict)),
    ]


def stream(data, extra=b"", length=None):
    length = len(data) if length is None else length
    return b"<< /Length " + str(length).encode() + b" " + extra + b">>\nstream\n" + data + b"\nendstream"


def body(objects, start=b"%PDF-1.4\n%\xe2\xe3\xcf\xd3\n"):
    """Serializes objects; returns (bytes, {num: offset})."""
    out = bytearray(start)
    offsets = {}
    for num, obj in objects:
        offsets[num] = len(out)
        out += b"%d 0 obj\n" % num + obj + b"\nendobj\n"
    return out, offsets


def classic_xref(out, offsets, trailer, size=None):
    xref = len(out)
    size = size if size is not None else max(offsets) + 1
    out += b"xref\n0 %d\n0000000000 65535 f \n" % size
    for n in range(1, size):
        if n in offsets:
            out += b"%010d 00000 n \n" % offsets[n]
        else:
            out += b"0000000000 00000 f \n"
    out += b"trailer\n<< /Size %d " % size + trailer + b">>\nstartxref\n%d\n%%%%EOF\n" % xref
    return out


def simple(objects, trailer=b"/Root 1 0 R ", start=b"%PDF-1.4\n%\xe2\xe3\xcf\xd3\n"):
    out, offsets = body(objects, start)
    return classic_xref(out, offsets, trailer)


def write(name, data):
    with open(os.path.join(OUT, name), "wb") as f:
        f.write(bytes(data))


def xref_stream_bytes(entries, size, extra=b"", index=None):
    """entries: list of (type, f2, f3) for each object in index order; PNG Up predictor, widths 1 3 1."""
    rows = b""
    prev = bytes(5)
    for t, f2, f3 in entries:
        row = struct.pack(">B", t) + f2.to_bytes(3, "big") + struct.pack(">B", f3)
        rows += b"\x02" + bytes((row[i] - prev[i]) & 0xFF for i in range(5))
        prev = row
    data = zlib.compress(rows, 9)
    idx = b"" if index is None else b"/Index [" + b" ".join(str(i).encode() for i in index) + b"] "
    return stream(data, b"/Type /XRef /Size %d /W [1 3 1] " % size + idx +
                  b"/Filter /FlateDecode /DecodeParms << /Predictor 12 /Columns 5 >> " + extra)


def lzw_encode(data, early=1):
    """PDF /LZWDecode encoder: starts with a clear code, clears when the table is full, ends with end-of-data."""
    out, acc, nacc = bytearray(), 0, 0

    def put(code, width):
        nonlocal acc, nacc
        acc = (acc << width) | code
        nacc += width
        while nacc >= 8:
            nacc -= 8
            out.append((acc >> nacc) & 0xFF)

    def width_for(n):  # n: entries the decoder will have when it reads the code
        n += early
        return 9 if n < 512 else 10 if n < 1024 else 11 if n < 2048 else 12

    table, nxt = {bytes([i]): i for i in range(256)}, 258
    put(256, 9)
    w = b""
    for c in data:
        wc = w + bytes([c])
        if wc in table:
            w = wc
            continue
        put(table[w], width_for(nxt - 1 if nxt > 258 else 258))
        table[wc] = nxt
        nxt += 1
        w = bytes([c])
        if nxt >= 4094:
            put(table[w], width_for(nxt - 1))
            put(256, width_for(nxt))
            table, nxt, w = {bytes([i]): i for i in range(256)}, 258, b""
    if w:
        put(table[w], width_for(nxt - 1 if nxt > 258 else 258))
        nxt += 1
    put(257, width_for(nxt - 1))
    if nacc:
        out.append((acc << (8 - nacc)) & 0xFF)
    return bytes(out)


def png_bytes(width, height, rgb, text=b""):
    """An RGB PNG stored with zlib level 0 and an optional tEXt chunk: plenty for Leanify to remove."""
    def chunk(kind, data):
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data) & 0xFFFFFFFF)
    raw = b"".join(b"\0" + rgb[y * width * 3:(y + 1) * width * 3] for y in range(height))
    out = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0))
    if text:
        out += chunk(b"tEXt", text)
    return out + chunk(b"IDAT", zlib.compress(raw, 0)) + chunk(b"IEND", b"")


def jpeg_info(data):
    """(width, height, components) from the SOF segment."""
    i = 2
    while i < len(data):
        marker, length = data[i + 1], struct.unpack(">H", data[i + 2:i + 4])[0]
        if marker in (0xC0, 0xC1, 0xC2):
            h, w = struct.unpack(">HH", data[i + 5:i + 9])
            return w, h, data[i + 9]
        i += 2 + length
    raise ValueError("no SOF")


def main():
    # Uncompressed content stream, comments and loose whitespace, an unreferenced object, a gap in the numbering.
    objs = page_objects(PAGE_TEXT)
    objs.append((7, b"(not referenced)"))
    out, offsets = body(objs)
    out = out.replace(b"/Type /Pages", b"/Type  /Pages % a comment\n ")
    offsets = {}
    pos = 0
    for num in (1, 2, 3, 4, 5, 7):
        pos = out.index(b"%d 0 obj" % num, pos)
        offsets[num] = pos
    write("pdf_uncompressed.pdf", classic_xref(out, offsets, b"/Root 1 0 R "))

    # Flate content at a low level (zopfli wins), indirect /Length, Info dictionary, ID.
    data = zlib.compress(PAGE_TEXT, 1)
    objs = page_objects(data, b"/Filter /FlateDecode ")
    objs[4] = (5, b"<< /Length 6 0 R /Filter /FlateDecode >>\nstream\n" + data + b"\nendstream")
    objs.append((6, str(len(data)).encode()))
    objs.append((8, b"<< /Title (Test \\(1\\)) /Producer <4C65616E696679> >>"))
    write("pdf_flate.pdf", simple(objs, b"/Root 1 0 R /Info 8 0 R /ID [<00112233445566778899AABBCCDDEEFF> "
                                        b"<00112233445566778899AABBCCDDEEFF>] "))

    # Incremental update: a second revision replaces the content stream and frees object 7.
    objs = page_objects(PAGE_TEXT)
    objs.append((7, b"(old)"))
    out, offsets = body(objs)
    out = classic_xref(out, offsets, b"/Root 1 0 R ")
    prev = out.rindex(b"\nxref\n") + 1
    new_content = PAGE_TEXT.replace(b"Hello", b"Howdy")
    off5 = len(out)
    out += b"5 0 obj\n" + stream(new_content) + b"\nendobj\n"
    xref = len(out)
    out += (b"xref\n0 1\n0000000000 65535 f \n5 1\n%010d 00000 n \n7 1\n0000000000 00001 f \n" % off5 +
            b"trailer\n<< /Size 8 /Root 1 0 R /Prev %d >>\nstartxref\n%d\n%%%%EOF\n" % (prev, xref))
    write("pdf_incremental.pdf", out)

    # PDF 1.5: xref stream with predictor, object stream holding the page tree.
    objs = page_objects(PAGE_TEXT)
    in_objstm = [o for o in objs if o[0] in (2, 3, 4)]
    header = b" ".join(b"%d %d" % (n, 0) for n, _ in in_objstm)
    offsets_in, parts, pos = [], [], 0
    for n, b in in_objstm:
        offsets_in.append(pos)
        parts.append(b)
        pos += len(b) + 1
    header = b" ".join(b"%d %d" % (n, o) for (n, _), o in zip(in_objstm, offsets_in)) + b" "
    objstm_data = header + b"\n".join(parts) + b"\n"
    objstm = stream(zlib.compress(objstm_data, 6),
                    b"/Type /ObjStm /N 3 /First %d /Filter /FlateDecode " % len(header))
    top = [o for o in objs if o[0] in (1, 5)] + [(6, objstm)]
    out, offsets = body(top, b"%PDF-1.5\n%\xe2\xe3\xcf\xd3\n")
    entries = [(0, 0, 255), (1, offsets[1], 0), (2, 6, 0), (2, 6, 1), (2, 6, 2), (1, offsets[5], 0),
               (1, offsets[6], 0)]
    xref_off = len(out)
    entries.append((1, xref_off, 0))
    out += b"7 0 obj\n" + xref_stream_bytes(entries, 8, b"/Root 1 0 R ") + b"\nendobj\n"
    out += b"startxref\n%d\n%%%%EOF\n" % xref_off
    write("pdf_xref_stream.pdf", out)

    # Hybrid: a classic table for the top-level objects plus /XRefStm for the ones in an object stream.
    out, offsets = body(top, b"%PDF-1.5\n%\xe2\xe3\xcf\xd3\n")
    stm_off = len(out)
    hybrid_entries = [(2, 6, 0), (2, 6, 1), (2, 6, 2)]
    out += b"7 0 obj\n" + xref_stream_bytes(hybrid_entries, 8, b"", index=[2, 3]) + b"\nendobj\n"
    xref = len(out)
    out += b"xref\n0 2\n0000000000 65535 f \n%010d 00000 n \n" % offsets[1]
    out += b"5 3\n%010d 00000 n \n%010d 00000 n \n%010d 00000 n \n" % (offsets[5], offsets[6], stm_off)
    out += b"trailer\n<< /Size 8 /Root 1 0 R /XRefStm %d >>\nstartxref\n%d\n%%%%EOF\n" % (stm_off, xref)
    write("pdf_hybrid.pdf", out)

    # Strings, names and numbers in every syntax form; balanced and unbalanced parentheses.
    extra = (b"/Test [ (a\\(b\\)c) (unbalanced \\) paren) (oct\\101\\60\\0) (line\\\ncontinued) <48656c6c6f> "
             b"<4> /Name#20With#23Hash /A;B .5 -.5 +3 4. -0.0 true false null [ [ [ ] ] ] << /K [1 0 R] >> "
             b"(\\r\\n\\t\\b\\f\\\\) (\xe9\xff) ] ")
    write("pdf_syntax.pdf", simple(page_objects(PAGE_TEXT, b"", extra)))

    # XMP metadata stays uncompressed; the content stream gets compressed.
    xmp = (b'<?xpacket begin="" id="W5M0MpCehiHzreSzNTczkc9d"?><x:xmpmeta xmlns:x="adobe:ns:meta/">' +
           b" " * 400 + b'</x:xmpmeta><?xpacket end="w"?>')
    objs = page_objects(PAGE_TEXT, b"", b"/Metadata 6 0 R ")
    objs.append((6, stream(xmp, b"/Type /Metadata /Subtype /XML ")))
    write("pdf_metadata.pdf", simple(objs))

    # A Flate image with a PNG predictor (the predictor is kept), and a Flate stream that doesn't decode (copied).
    w, h = 16, 16
    raw = b"".join(b"\x02" + bytes((x * 16 + y) & 0xFF for x in range(w)) for y in range(h))
    img = zlib.compress(raw, 1)
    objs = page_objects(PAGE_TEXT, b"", b"")
    objs[2] = (3, b"<< /Type /Page /Parent 2 0 R /MediaBox [ 0 0 612 792 ] /Resources << /XObject << /Im1 6 0 R >> "
                  b"/Font << /F1 4 0 R >> >> /Contents [5 0 R 7 0 R] >>")
    objs.append((6, stream(img, b"/Type /XObject /Subtype /Image /Width 16 /Height 16 /ColorSpace /DeviceGray "
                                b"/BitsPerComponent 8 /Filter /FlateDecode "
                                b"/DecodeParms << /Predictor 15 /Columns 16 >> ")))
    objs.append((7, stream(b"x\x9cnot really deflate data", b"/Filter /FlateDecode ")))
    write("pdf_predictor.pdf", simple(objs))

    # Object streams need PDF 1.5: a 1.4 header with catalog /Version /1.5 qualifies.
    write("pdf_catalog_version.pdf", simple(page_objects(PAGE_TEXT, b"", b"/Version /1.5 ")))

    # PDF/A-1 forbids object streams: a 1.5 file claiming it keeps a classic xref table.
    pdfa = (b'<?xpacket begin="" id="W5M0MpCehiHzreSzNTczkc9d"?><x:xmpmeta xmlns:x="adobe:ns:meta/">'
            b'<rdf:RDF xmlns:rdf="http://www.w3.org/1999/02/22-rdf-syntax-ns#"><rdf:Description rdf:about="" '
            b'xmlns:pdfaid="http://www.aiim.org/pdfa/ns/id/" pdfaid:part="1" pdfaid:conformance="B"/></rdf:RDF>'
            b'</x:xmpmeta><?xpacket end="w"?>')
    objs = page_objects(PAGE_TEXT, b"", b"/Metadata 6 0 R ")
    objs.append((6, stream(pdfa, b"/Type /Metadata /Subtype /XML ")))
    write("pdf_pdfa1.pdf", simple(objs, start=b"%PDF-1.5\n%\xe2\xe3\xcf\xd3\n"))

    # A reference to a missing object above every real one: the object streams and xref stream written for it must
    # get numbers above it, or the reference would suddenly resolve.
    write("pdf_dangling_ref.pdf", simple(page_objects(PAGE_TEXT, b"", b"/Missing 9 0 R "),
                                         start=b"%PDF-1.5\n%\xe2\xe3\xcf\xd3\n"))

    # Embedded JPEGs: re-encoded losslessly with every marker segment kept (Exif/XMP/IPTC/comment, Adobe APP14).
    jpegs = [open(os.path.join(OUT, n), "rb").read() for n in ("plain.jpg", "jpeg_metadata.jpg")] + [CMYK_JPEG]
    objs = page_objects(b"q 100 0 0 100 50 600 cm /Im6 Do Q q 100 0 0 100 200 600 cm /Im7 Do Q "
                        b"q 150 0 0 100 350 600 cm /Im8 Do Q\n")
    objs[2] = (3, b"<< /Type /Page /Parent 2 0 R /MediaBox [ 0 0 612 792 ] "
                  b"/Resources << /XObject << /Im6 6 0 R /Im7 7 0 R /Im8 8 0 R >> >> /Contents 5 0 R >>")
    for num, data in zip((6, 7, 8), jpegs):
        w, h, n = jpeg_info(data)
        cs = {1: b"/DeviceGray", 3: b"/DeviceRGB", 4: b"/DeviceCMYK"}[n]
        decode = b"/Decode [1 0 1 0 1 0 1 0] " if n == 4 else b""
        objs.append((num, stream(data, b"/Type /XObject /Subtype /Image /Width %d /Height %d /ColorSpace " % (w, h) +
                                 cs + b" /BitsPerComponent 8 " + decode + b"/Filter /DCTDecode ")))
    write("pdf_jpeg.pdf", simple(objs))

    # Damaged embedded JPEGs stay as they are (the rest of the file is still rewritten): a truncated one, which the
    # decoder would fill with grey, and a small one with a valid header declaring 24000 x 24000 pixels, whose
    # coefficients would take 1.7 GB of memory (over the 1 GiB minimum budget).
    huge = bytearray(open(os.path.join(OUT, "plain.jpg"), "rb").read())
    i = 2
    while huge[i + 1] not in (0xC0, 0xC1, 0xC2):
        i += 2 + struct.unpack(">H", huge[i + 2:i + 4])[0]
    huge[i + 5:i + 9] = struct.pack(">HH", 24000, 24000)
    for name, data in (("pdf_jpeg_truncated.pdf", open(os.path.join(OUT, "jpeg_truncated.jpg"), "rb").read()),
                       ("pdf_jpeg_huge_dimensions.pdf", bytes(huge))):
        w, h, n = jpeg_info(data)
        objs = page_objects(b"q 100 0 0 100 50 600 cm /Im6 Do Q\n")
        objs[2] = (3, b"<< /Type /Page /Parent 2 0 R /MediaBox [ 0 0 612 792 ] "
                      b"/Resources << /XObject << /Im6 6 0 R >> >> /Contents 5 0 R >>")
        cs = {1: b"/DeviceGray", 3: b"/DeviceRGB", 4: b"/DeviceCMYK"}[n]
        objs.append((6, stream(data, b"/Type /XObject /Subtype /Image /Width %d /Height %d /ColorSpace " % (w, h) +
                               cs + b" /BitsPerComponent 8 /Filter /DCTDecode ")))
        write(name, simple(objs))

    # Duplicate images: 6/7 are identical once their soft masks 8/9 (identical too) are merged; 10 is identical to 6
    # but a structure tree points at it (/OBJR), so it stays; the identical forms 11/12 stay separate.
    pixels = zlib.compress(bytes((x * 7) & 0xFF for x in range(32 * 32 * 3)), 9)
    mask = zlib.compress(bytes((x * 3) & 0xFF for x in range(32 * 32)), 9)
    img = b"/Type /XObject /Subtype /Image /Width 32 /Height 32 /BitsPerComponent 8 /Filter /FlateDecode "
    form = b"/Type /XObject /Subtype /Form /BBox [0 0 1 1] "
    objs = page_objects(b"q 100 0 0 100 50 600 cm /A Do Q q 100 0 0 100 200 600 cm /B Do Q "
                        b"q 100 0 0 100 350 600 cm /C Do Q /F1 Do /F2 Do\n", b"", b"/StructTreeRoot 13 0 R ")
    objs[2] = (3, b"<< /Type /Page /Parent 2 0 R /MediaBox [ 0 0 612 792 ] /Resources << /XObject << /A 6 0 R "
                  b"/B 7 0 R /C 10 0 R /F1 11 0 R /F2 12 0 R >> >> /Contents 5 0 R >>")
    objs += [(6, stream(pixels, img + b"/ColorSpace /DeviceRGB /SMask 8 0 R ")),
             (7, stream(pixels, img + b"/ColorSpace /DeviceRGB /SMask 9 0 R ")),
             (8, stream(mask, img + b"/ColorSpace /DeviceGray ")),
             (9, stream(mask, img + b"/ColorSpace /DeviceGray ")),
             (10, stream(pixels, img + b"/ColorSpace /DeviceRGB /SMask 8 0 R ")),
             (11, stream(b"0 0 1 rg 0 0 1 1 re f", form)),
             (12, stream(b"0 0 1 rg 0 0 1 1 re f", form)),
             (13, b"<< /Type /StructTreeRoot /K << /S /Figure /K << /Type /OBJR /Obj 10 0 R >> >> >>")]
    write("pdf_duplicate_images.pdf", simple(objs))

    # ASCII layers are removed: ASCII85 over Flate (content), ASCIIHex alone with an odd digit count (content), ASCII85
    # over a JPEG (then re-encoded). Stream 9 has data after "~>", so its encoding is kept as it is.
    a85 = lambda d: base64.a85encode(d, wrapcol=72) + b"~>"
    jpeg = open(os.path.join(OUT, "plain.jpg"), "rb").read()
    w, h, n = jpeg_info(jpeg)
    objs = page_objects(b"", b"", b"")
    objs[2] = (3, b"<< /Type /Page /Parent 2 0 R /MediaBox [ 0 0 612 792 ] /Resources << /Font << /F1 4 0 R >> "
                  b"/XObject << /Im 8 0 R >> >> /Contents [5 0 R 6 0 R 7 0 R 9 0 R] >>")
    objs[4] = (5, stream(a85(zlib.compress(PAGE_TEXT, 6)), b"/Filter [/ASCII85Decode /FlateDecode] "))
    objs.append((6, stream(b"0 0 1 rg 10 10 50 50 re f 1 0 0 rg\n".hex().encode() + b"3>", b"/Filter /ASCIIHexDecode ")))
    objs.append((7, stream(a85(b"q 200 0 0 150 300 400 cm /Im Do Q\n" + bytes(8)), b"/Filter /ASCII85Decode ")))
    objs.append((8, stream(a85(jpeg), b"/Type /XObject /Subtype /Image /Width %d /Height %d " % (w, h) +
                           b"/ColorSpace /DeviceRGB /BitsPerComponent 8 /Filter [/ASCII85Decode /DCTDecode] ")))
    objs.append((9, stream(a85(b"0 g\n") + b" junk", b"/Filter /ASCII85Decode ")))
    write("pdf_ascii.pdf", simple(objs))

    # ASCII85 over Flate data that doesn't decode: the ASCII layer still goes, the Flate bytes stay as they are (found
    # by fuzzing: verification used to require the Flate layer to decode).
    bad = bytearray(zlib.compress(PAGE_TEXT, 6))
    bad[len(bad) // 2] ^= 0xFF
    objs = page_objects(PAGE_TEXT)
    objs.append((6, stream(a85(bytes(bad)), b"/Filter [/ASCII85Decode /FlateDecode] ")))
    objs[2] = (3, objs[2][1].replace(b"/Contents 5 0 R", b"/Contents [5 0 R 6 0 R]"))
    write("pdf_ascii_bad_flate.pdf", simple(objs))

    # Image predictors: a smooth RGB image without one gets PNG prediction; one with TIFF prediction (2) is
    # re-predicted. Pixels stay the same; only /DecodeParms and the data change.
    w, h = 64, 48
    rgb = bytes(v for y in range(h) for x in range(w) for v in ((x * 4) & 0xFF, (y * 5) & 0xFF, (x + y) & 0xFF))
    tiff = bytearray(rgb)
    for y in range(h):
        for i in range(w * 3 - 1, 2, -1):
            tiff[y * w * 3 + i] = (tiff[y * w * 3 + i] - tiff[y * w * 3 + i - 3]) & 0xFF
    img = b"/Type /XObject /Subtype /Image /Width 64 /Height 48 /ColorSpace /DeviceRGB /BitsPerComponent 8 "
    objs = page_objects(b"q 128 0 0 96 50 600 cm /A Do Q q 128 0 0 96 250 600 cm /B Do Q\n")
    objs[2] = (3, b"<< /Type /Page /Parent 2 0 R /MediaBox [ 0 0 612 792 ] /Resources << /XObject << /A 6 0 R "
                  b"/B 7 0 R >> >> /Contents 5 0 R >>")
    objs.append((6, stream(zlib.compress(rgb, 9), img + b"/Filter /FlateDecode ")))
    objs.append((7, stream(zlib.compress(bytes(tiff), 9), img + b"/Filter /FlateDecode "
                           b"/DecodeParms << /Predictor 2 /Colors 3 /Columns 64 >> ")))
    write("pdf_image_predictor.pdf", simple(objs))

    # LZW streams become Flate: a content stream (EarlyChange 1, the default), an image with the TIFF predictor and
    # EarlyChange 0 (the predictor stays), one under ASCII85. An LZW stream without its end-of-data code is kept.
    w, h = 16, 12
    pixels = bytes((x * 16 + y * 3 + c * 40) & 0xFF for y in range(h) for x in range(w) for c in range(3))
    tiff = bytearray(pixels)
    for y in range(h):
        for i in range(w * 3 - 1, 2, -1):
            tiff[y * w * 3 + i] = (tiff[y * w * 3 + i] - tiff[y * w * 3 + i - 3]) & 0xFF
    img = b"/Type /XObject /Subtype /Image /Width 16 /Height 12 /ColorSpace /DeviceRGB /BitsPerComponent 8 "
    broken = lzw_encode(PAGE_TEXT)[:-3]
    objs = page_objects(lzw_encode(PAGE_TEXT), b"/Filter /LZWDecode ")
    objs[2] = (3, b"<< /Type /Page /Parent 2 0 R /MediaBox [ 0 0 612 792 ] /Resources << /Font << /F1 4 0 R >> "
                  b"/XObject << /Im 6 0 R /Unused 8 0 R >> >> /Contents [ 5 0 R 7 0 R ] >>")
    objs.append((6, stream(lzw_encode(bytes(tiff), early=0), img + b"/Filter /LZWDecode "
                           b"/DecodeParms << /Predictor 2 /Colors 3 /Columns 16 /EarlyChange 0 >> ")))
    objs.append((7, stream(a85(lzw_encode(b"q 160 0 0 120 300 300 cm /Im Do Q\n" * 4)),
                           b"/Filter [ /ASCII85Decode /LZWDecode ] ")))
    objs.append((8, stream(broken, b"/Type /XObject /Subtype /Form /BBox [ 0 0 10 10 ] /Filter /LZWDecode ")))
    write("pdf_lzw.pdf", simple(objs))

    # Embedded files: a PNG (Flate, /Params with /Size and /CheckSum) and a JSON file (no filter, /Size only) in the
    # EmbeddedFiles name tree, and a text file in a file attachment annotation, which Leanify can't shrink.
    png = png_bytes(w, h, pixels, b"Comment\0made by make_pdf_inputs.py")
    js = b'{ "a" : 1 ,  "b" : [ 1 , 2 ] }'
    import hashlib
    objs = page_objects(PAGE_TEXT, extra_root=b"/Names << /EmbeddedFiles << /Names [ (data.json) 8 0 R "
                                                b"(image.png) 6 0 R ] >> >> ")
    objs[2] = (3, objs[2][1].replace(b"/Contents 5 0 R", b"/Contents 5 0 R /Annots [ 10 0 R ]"))
    objs.append((6, b"<< /Type /Filespec /F (image.png) /UF (image.png) /EF << /F 7 0 R >> >>"))
    objs.append((7, stream(zlib.compress(png, 6), b"/Type /EmbeddedFile /Subtype /image#2Fpng /Filter /FlateDecode "
                           b"/Params << /Size " + str(len(png)).encode() + b" /CheckSum <" +
                           hashlib.md5(png).hexdigest().encode() + b"> /ModDate (D:20260101000000Z) >> ")))
    objs.append((8, b"<< /Type /Filespec /F (data.json) /EF << /F 9 0 R >> >>"))
    objs.append((9, stream(js, b"/Type /EmbeddedFile /Params << /Size " + str(len(js)).encode() + b" >> ")))
    objs.append((10, b"<< /Type /Annot /Subtype /FileAttachment /Rect [ 10 10 30 30 ] /FS << /Type /Filespec "
                     b"/F (notes.txt) /EF << /F 11 0 R >> >> >>"))
    objs.append((11, stream(b"Plain notes, nothing to remove.\n", b"/Type /EmbeddedFile ")))
    write("pdf_embedded.pdf", simple(objs))

    # Linearized inputs are linearized again (unless --pdf-linearize never). The input's linearization data needn't
    # be right: it is dropped and rebuilt.
    lin = page_objects(PAGE_TEXT)
    lin.insert(0, (9, b"<< /Linearized 1 /L 1000 /H [ 0 0 ] /O 3 /E 0 /N 1 /T 0 >>"))
    write("pdf_linearized.pdf", simple(lin))

    # Three pages: a font all pages use, one pages 2 and 3 share, private images and graphics state, a thumbnail,
    # a link annotation pointing at page 2, outlines shown at open (/PageMode /UseOutlines), /OpenAction, /Info and
    # /ID. PDF 1.5, so object streams are tried too.
    def text(s):
        return zlib.compress((b"BT /F1 24 Tf 72 720 Td (" + s + b") Tj ET\n") * 10, 9)
    w, h = 16, 12
    img = b"/Type /XObject /Subtype /Image /Width 16 /Height 12 /ColorSpace /DeviceRGB /BitsPerComponent 8 "
    pixels = bytes((x * 16 + y) & 0xFF for y in range(h) for x in range(w) for _ in range(3))
    multi = [
        (30, b"<< /Linearized 1 /L 1 /H [ 0 0 ] /O 3 /E 0 /N 3 /T 0 >>"),
        (1, b"<< /Type /Catalog /Pages 2 0 R /Outlines 20 0 R /PageMode /UseOutlines /OpenAction [ 3 0 R /Fit ] >>"),
        (2, b"<< /Type /Pages /Kids [ 3 0 R 6 0 R 9 0 R ] /Count 3 >>"),
        (3, b"<< /Type /Page /Parent 2 0 R /MediaBox [ 0 0 612 792 ] /Resources << /Font << /F1 4 0 R >> "
            b"/XObject << /Im1 12 0 R >> >> /Contents 5 0 R /Thumb 13 0 R /Annots [ 14 0 R ] >>"),
        (4, b"<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>"),
        (5, stream(text(b"One") + b"", b"/Filter /FlateDecode ")),
        (6, b"<< /Type /Page /Parent 2 0 R /MediaBox [ 0 0 612 792 ] /Resources << /Font << /F1 4 0 R /F2 15 0 R >> "
            b"/ExtGState << /G 8 0 R >> >> /Contents 7 0 R >>"),
        (7, stream(text(b"Two"), b"/Filter /FlateDecode ")),
        (8, b"<< /Type /ExtGState /CA 0.5 >>"),
        (9, b"<< /Type /Page /Parent 2 0 R /MediaBox [ 0 0 612 792 ] /Resources << /Font << /F1 4 0 R /F2 15 0 R >> "
            b"/XObject << /Im2 11 0 R >> >> /Contents 10 0 R >>"),
        (10, stream(text(b"Three"), b"/Filter /FlateDecode ")),
        (11, stream(zlib.compress(pixels[::-1], 9), img + b"/Filter /FlateDecode ")),
        (12, stream(zlib.compress(pixels, 9), img + b"/Filter /FlateDecode ")),
        (13, stream(zlib.compress(pixels, 9), b"/Width 16 /Height 12 /ColorSpace /DeviceRGB /BitsPerComponent 8 "
                    b"/Filter /FlateDecode ")),
        (14, b"<< /Type /Annot /Subtype /Link /Rect [ 72 700 300 740 ] /Border [ 0 0 0 ] /Dest [ 6 0 R /Fit ] >>"),
        (15, b"<< /Type /Font /Subtype /Type1 /BaseFont /Times-Roman >>"),
        (16, b"<< /Title (Linearized test) /Producer (make_pdf_inputs.py) >>"),
        (20, b"<< /Type /Outlines /First 21 0 R /Last 22 0 R /Count 2 >>"),
        (21, b"<< /Title (One) /Parent 20 0 R /Next 22 0 R /Dest [ 3 0 R /Fit ] >>"),
        (22, b"<< /Title (Two) /Parent 20 0 R /Prev 21 0 R /Dest [ 6 0 R /Fit ] >>"),
    ]
    write("pdf_linearized_multi.pdf", simple(multi, b"/Root 1 0 R /Info 16 0 R /ID [ <0123456789ABCDEF0123456789ABCDEF> "
                                                  b"<0123456789ABCDEF0123456789ABCDEF> ] ",
                                             start=b"%PDF-1.5\n%\xe2\xe3\xcf\xd3\n"))

    # Pass-through cases: these must come out byte-identical.

    enc = page_objects(PAGE_TEXT)
    enc.append((6, b"<< /Filter /Standard /V 1 /R 2 /O (0123456789abcdef0123456789abcdef) "
                   b"/U (0123456789abcdef0123456789abcdef) /P -4 >>"))
    write("pdf_encrypted.pdf", simple(enc, b"/Root 1 0 R /Encrypt 6 0 R /ID [<00> <00>] "))

    sig = page_objects(PAGE_TEXT, b"", b"/AcroForm << /Fields [6 0 R] /SigFlags 3 >> ")
    sig.append((6, b"<< /FT /Sig /T (Signature1) /V << /Type /Sig /Filter /Adobe.PPKLite /ByteRange [0 0 0 0] "
                   b"/Contents <00> >> >>"))
    write("pdf_signed.pdf", simple(sig))

    broken = bytearray(simple(page_objects(PAGE_TEXT)))
    i = broken.index(b"xref\n0 6\n") + len(b"xref\n0 6\n0000000000 65535 f \n")
    broken[i:i + 10] = b"%010d" % (int(broken[i:i + 10]) + 3)
    write("pdf_broken_xref.pdf", broken)

    write("pdf_trailing_data.pdf", simple(page_objects(PAGE_TEXT)) + b"PK\x03\x04 appended data")

    # /Length stops short of a comment-like tail before "endstream": readers that trust /Length and readers that
    # search for "endstream" would see different data.
    short = page_objects(PAGE_TEXT)
    short[4] = (5, stream(PAGE_TEXT + b"%tail", length=len(PAGE_TEXT)))
    write("pdf_length_comment.pdf", simple(short))

    # /Root points at a free object: nothing to rewrite.
    write("pdf_no_catalog.pdf", simple(page_objects(PAGE_TEXT), b"/Root 9 0 R "))

    dup = page_objects(PAGE_TEXT)
    dup[3] = (4, b"<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica /BaseFont /Courier >>")
    write("pdf_duplicate_key.pdf", simple(dup))


if __name__ == "__main__":
    main()
