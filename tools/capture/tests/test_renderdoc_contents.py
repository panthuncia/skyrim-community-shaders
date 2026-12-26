"""The comparison with RenderDoc's textures. Run: python -m pytest tools/capture/tests"""

import pathlib
import struct
import sys

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1]))

import renderdoc_contents


def test_ranges_against_texels():
    texels = struct.pack("<4e", 0.25, 2, -1, float("nan"))
    row = {"format": "R16_Float", "min": [-1, 0, 0, 1], "max": [2, 0, 0, 1], "nan": 1, "inf": 0}
    assert renderdoc_contents.check_range(row, texels) == []
    assert "max" in renderdoc_contents.check_range({**row, "max": [3, 0, 0, 1]}, texels)[0]
    assert "NaN" in renderdoc_contents.check_range({**row, "nan": 0}, texels)[0]
    assert renderdoc_contents.check_range({**row, "format": "BC7"}, texels) is None


def test_small_floats():
    one = 15 << 6 | (15 << 6) << 11 | (15 << 5) << 22
    assert [float(c[0]) for c in renderdoc_contents.channels_of("R11G11B10_Float", struct.pack("<I", one))] == [1, 1, 1]
