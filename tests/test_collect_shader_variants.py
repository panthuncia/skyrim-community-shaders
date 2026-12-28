import contextlib
import importlib.util
import io
import tempfile
import unittest
import zipfile
from pathlib import Path

_spec = importlib.util.spec_from_file_location("collect_shader_variants", Path(__file__).parents[1] / "tools" / "collect-shader-variants.py")
collect = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(collect)

LAYOUT = "# key layout C2918622AD1A9FFF"
OLD = "deferred-water\t26 26 1 |"
NEW = "shadow\t67190927 1 0 2 1 |"
PROGRAM = "menu-scenes-(Effect)\t67 1 0"
SHADER = "spirv\tLighting.hlsl\tmain\tps_6_6\tPSHADER VC FLAGS=0x10"


class CollectTests(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.root = Path(folder.name)
        self.pack = self.root / "package" / "ShaderCacheORG" / "pack"
        self.pack.mkdir(parents=True)
        (self.pack / "dclf-pipelines-vulkan.txt").write_text(f"{LAYOUT}\n{OLD}\n", encoding="utf-8")
        (self.pack / "engine-draw-programs.txt").write_text("", encoding="utf-8")

    def capture(self, name, files, compression=zipfile.ZIP_STORED):
        path = self.root / name
        with zipfile.ZipFile(path, "w", compression) as archive:
            for file, lines in files.items():
                archive.writestr(file, "\n".join(lines) + "\n")
        return path

    def run_tool(self, *arguments):
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            collect.main([str(self.root / "package"), *map(str, arguments)])
        return out.getvalue()

    def test_adds_only_new_lines_and_only_when_asked(self):
        capture = self.capture("a.zip", {
            "CS-1/shader-variants/dclf-pipelines-vulkan.txt": [LAYOUT, OLD, NEW],
            "CS-1/shader-variants/engine-draw-programs.txt": [PROGRAM],
        })
        before = (self.pack / "dclf-pipelines-vulkan.txt").read_text(encoding="utf-8")
        self.assertIn("dclf-pipelines-vulkan.txt: 1 new", self.run_tool(capture))
        self.assertEqual((self.pack / "dclf-pipelines-vulkan.txt").read_text(encoding="utf-8"), before)
        self.run_tool(capture, "--write")
        self.run_tool(capture, "--write")
        self.assertEqual((self.pack / "dclf-pipelines-vulkan.txt").read_text(encoding="utf-8"), f"{LAYOUT}\n{OLD}\n{NEW}\n")
        self.assertEqual((self.pack / "engine-draw-programs.txt").read_text(encoding="utf-8"), f"{PROGRAM}\n")

    def test_leaves_out_another_key_layout_and_other_text(self):
        other = self.capture("a.zip", {"shader-variants/dclf-pipelines-vulkan.txt": ["# key layout 0", NEW]})
        broken = self.capture("b.zip", {"shader-variants/dclf-pipelines-vulkan.txt": [LAYOUT, "../../x\t1", "shadow\t$(1)"]})
        text = self.run_tool(other, broken, "--write")
        self.assertIn("0 new, 1 lists of another key layout", text)
        self.assertIn("2 lines of another form", text)

    def test_a_file_that_is_no_zip_does_not_stop_the_others(self):
        bad = self.root / "bad.zip"
        bad.write_bytes(b"no zip")
        good = self.capture("a.zip", {"shader-variants/dclf-pipelines-vulkan.txt": [LAYOUT, NEW]})
        self.assertIn("dclf-pipelines-vulkan.txt: 1 new", self.run_tool(bad, good))

    def test_a_damaged_zip_does_not_stop_the_others(self):
        lines = {"shader-variants/dclf-pipelines-vulkan.txt": [LAYOUT, NEW]}
        bad = self.capture("bad.zip", lines, zipfile.ZIP_DEFLATED)
        with zipfile.ZipFile(bad) as archive:
            name = archive.infolist()[0].filename
        data = bytearray(bad.read_bytes())
        # A block type that deflate does not have, in the first byte after the entry's header of 30 bytes and its name.
        data[30 + len(name)] = 0xFF
        bad.write_bytes(data)
        text = self.run_tool(bad, self.capture("a.zip", lines))
        self.assertIn("capture 1: left out, it cannot be read (error)", text)
        self.assertIn("dclf-pipelines-vulkan.txt: 1 new", text)

    def test_makes_a_list_that_the_package_lacks(self):
        name = "dclf-pipelines-d3d12.txt"
        other = self.capture("a.zip", {f"shader-variants/{name}": ["# no layout", OLD]})
        first = self.capture("b.zip", {f"shader-variants/{name}": [LAYOUT, NEW]})
        self.assertIn(f"{name}: 1 new, 1 lists of another key layout", self.run_tool(other, first, "--write"))
        self.assertEqual((self.pack / name).read_text(encoding="utf-8"), f"{LAYOUT}\n{NEW}\n")

    def test_keeps_a_shader_without_defines(self):
        plain = "dxil\tCopy.hlsl\tmain\tcs_6_6\t"
        capture = self.capture("a.zip", {"shader-variants/compiled-shaders.txt": ["# compiled shaders of 1.0 x", SHADER, plain]})
        out = self.root / "shaders.tsv"
        text = self.run_tool(capture, "--out", out)
        self.assertIn("compiled shaders: 2 different ones in 2 files", text)
        self.assertNotIn("another form", text)
        self.assertIn(f"\t{plain}\n", out.read_text(encoding="utf-8"))

    def test_counts_the_players_who_compiled_a_shader(self):
        captures = [self.capture(f"{i}.zip", {"shader-variants/compiled-shaders.txt": ["# compiled shaders of 1.0 x", SHADER]}) for i in range(2)]
        out = self.root / "shaders.tsv"
        self.assertIn("compiled shaders: 1 different ones in 1 files", self.run_tool(*captures, "--out", out))
        self.assertEqual(out.read_text(encoding="utf-8"), f"2\tcompiled shaders of 1.0 x\t{SHADER}\n")


if __name__ == "__main__":
    unittest.main()
