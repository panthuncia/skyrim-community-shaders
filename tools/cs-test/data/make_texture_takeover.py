"""Writes the texture-takeover data folder (texture-takeover.toml): DDS files in shapes and formats that game textures rarely have.

Each is one colour where a material reads it. What no material may show is magenta: the later slices of the array, the second cube, and
the first mip of the file that a plugin's view skips.
Run: python tools/cs-test/data/make_texture_takeover.py
"""

import struct
from pathlib import Path

TARGET = Path(__file__).resolve().parent / "texture-takeover" / "textures" / "cstest"
RGBA8, RGBG, GRGB, BC1 = 28, 68, 69, 71
GREEN, BLUE, ORANGE, YELLOW, WRONG = (32, 224, 32), (32, 64, 240), (240, 128, 16), (240, 224, 16), (255, 0, 255)


def rgba(width, height, colour):
    return bytes((*colour, 255)) * (width * height)


def packed(order):
    # Two texels in four bytes, with one red and one blue.
    return lambda width, height, colour: bytes(colour["rgb".index(c)] for c in order) * ((width + 1) // 2 * height)


def bc1(width, height, colour):
    r, g, b = colour
    end = (r >> 3) << 11 | (g >> 2) << 5 | b >> 3
    return struct.pack("<HHI", end, end, 0) * (((width + 3) // 4) * ((height + 3) // 4))


def write(name, texels, dxgi, side, colours, mips=None, cube=False, legacy=b"", first_mip=None):
    """colours has one per slice. first_mip replaces the colour of mip 0."""
    mips = mips or side.bit_length()
    caps2 = 0xFE00 if cube else 0
    # The FourCC names the format itself in a legacy header, and an extended header in the others.
    header = struct.pack("<7I44x", 124, 0x21007, side, side, 0, 0, mips) + struct.pack("<II4s5I", 32, 4, legacy or b"DX10", 0, 0, 0, 0, 0)
    header += struct.pack("<5I", 0x401008, caps2, 0, 0, 0)
    if not legacy:
        header += struct.pack("<5I", dxgi, 3, 4 if cube else 0, len(colours) // (6 if cube else 1), 0)
    data = b"".join(
        texels(max(side >> mip, 1), max(side >> mip, 1), first_mip if first_mip and mip == 0 else colour) for colour in colours for mip in range(mips)
    )
    TARGET.mkdir(parents=True, exist_ok=True)
    (TARGET / name).write_bytes(b"DDS " + header + data)
    print(TARGET / name)


def main():
    write("array.dds", rgba, RGBA8, 64, [GREEN, WRONG, WRONG])
    write("cubearray.dds", rgba, RGBA8, 32, [GREEN] * 6 + [WRONG] * 6, cube=True)
    write("oddsides.dds", bc1, BC1, 510, [BLUE])
    write("streamed.dds", bc1, BC1, 512, [YELLOW])
    write("rgbg.dds", packed("rgbg"), RGBG, 64, [ORANGE], legacy=b"RGBG")
    write("grgb.dds", packed("grgb"), GRGB, 64, [BLUE])
    write("mips.dds", rgba, RGBA8, 256, [GREEN], first_mip=WRONG)


if __name__ == "__main__":
    main()
