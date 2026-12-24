"""Captures: raw frames of the core to PNG, and contact sheets. Standard library only."""
import struct
import zlib


def read_raw(path):
    """(width, height, RGB bytes, top row first) of a frame that the core wrote (RGBA, bottom row first)."""
    with open(path, "rb") as f:
        width, height = struct.unpack("<II", f.read(8))
        rgba = f.read(width * height * 4)
    if len(rgba) != width * height * 4:
        raise ValueError("%s is truncated" % path)
    rgb = bytearray(width * height * 3)
    for channel in range(3):
        rgb[channel::3] = rgba[channel::4]
    stride = width * 3
    return width, height, b"".join(rgb[y * stride:(y + 1) * stride] for y in range(height - 1, -1, -1))


def write_png(path, width, height, rgb):
    stride = width * 3
    rows = b"".join(b"\0" + rgb[y * stride:(y + 1) * stride] for y in range(height))

    def chunk(kind, data):
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))

    with open(path, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n")
        f.write(chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)))
        f.write(chunk(b"IDAT", zlib.compress(rows, 6)))
        f.write(chunk(b"IEND", b""))


def read_png(path):
    """Reads back a PNG that write_png made (RGB, no row filters)."""
    with open(path, "rb") as f:
        data = f.read()
    width, height = struct.unpack(">II", data[16:24])
    pos, packed = 8, b""
    while pos < len(data):
        size, kind = struct.unpack(">I4s", data[pos:pos + 8])
        if kind == b"IDAT":
            packed += data[pos + 8:pos + 8 + size]
        pos += size + 12
    rows, stride = zlib.decompress(packed), width * 3 + 1
    if any(rows[y * stride] for y in range(height)):
        raise ValueError("%s uses row filters" % path)
    return width, height, b"".join(rows[y * stride + 1:(y + 1) * stride] for y in range(height))


def shrink(width, height, rgb, target):
    """Every n-th pixel, so that the width is at most `target`."""
    step = max(1, -(-width // target))
    if step == 1:
        return width, height, rgb
    out_w, out_h, stride = len(range(0, width, step)), len(range(0, height, step)), width * 3
    out = bytearray(out_w * out_h * 3)
    for row, y in enumerate(range(0, height, step)):
        line = rgb[y * stride:(y + 1) * stride]
        for channel in range(3):
            out[row * out_w * 3 + channel:(row + 1) * out_w * 3:3] = line[channel::step * 3]
    return out_w, out_h, bytes(out)


# 3x5 glyphs, one octal digit per row.
_FONT = {"0": "75557", "1": "26227", "2": "71747", "3": "71717", "4": "55711", "5": "74717", "6": "74757", "7": "71111",
         "8": "75757", "9": "75717", ".": "00002", "s": "03216", "f": "32722", " ": "00000", "-": "00700"}


def _label(rgb, width, x0, y0, text, scale=3):
    """White digits on a black bar, drawn into a bytearray image."""
    w, h = (len(text) * 4 + 1) * scale, 7 * scale
    for y in range(h):
        start = ((y0 + y) * width + x0) * 3
        rgb[start:start + w * 3] = bytes(w * 3)
    for i, char in enumerate(text):
        for row, bits in enumerate(_FONT.get(char, "00000")):
            for column in range(3):
                if not int(bits) >> (2 - column) & 1:
                    continue
                x = x0 + (i * 4 + 1 + column) * scale
                for y in range(scale):
                    start = ((y0 + (row + 1) * scale + y) * width + x) * 3
                    rgb[start:start + scale * 3] = b"\xff" * (scale * 3)


def contact_sheet(path, pictures, columns=3, tile=320):
    """`pictures` is a list of (label, png path). Tiles keep the order, left to right."""
    tiles = []
    for label, png in pictures:
        tiles.append((label,) + shrink(*read_png(png), target=tile))
    if not tiles:
        return False
    cell_h = max(t[2] for t in tiles)
    rows = -(-len(tiles) // columns)
    width, height = columns * tile, rows * cell_h
    sheet = bytearray(b"\x20" * (width * height * 3))
    for i, (label, w, h, rgb) in enumerate(tiles):
        x, y = i % columns * tile, i // columns * cell_h
        for row in range(h):
            start = ((y + row) * width + x) * 3
            sheet[start:start + w * 3] = rgb[row * w * 3:(row + 1) * w * 3]
        _label(sheet, width, x + 4, y + 4, label)
    write_png(path, width, height, bytes(sheet))
    return True
