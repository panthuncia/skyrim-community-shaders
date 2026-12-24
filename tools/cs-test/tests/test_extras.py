import sys

import pytest

import cstest
from cstest import checks, config, extras, runner
from cstest.config import ConfigError, resolve
from test_runner import game  # noqa: F401 - the fake game

MODULE = '''
from . import checks, config, extras, helper_of_extra

config.FIXED["run"]["meter"] = bool


def harness(merged, contract, harness):
    harness["meter"] = merged.get("run", {}).get("meter", False)


class Meter:
    def __init__(self, contract):
        self.calls = []

    def poll(self, status, games):
        self.calls.append("poll")

    def stop(self):
        self.calls.append("stop")

    def finish(self):
        self.calls.append("finish")

    def result(self, run_dir, started, cpu):
        return "meter", {"calls": self.calls, "failures": ["too much"], "inconclusive": True, "text": "metered"}


extras.HARNESS.append(harness)
extras.RECORDERS.append(lambda contract, harness, log: Meter(contract) if harness["meter"] else None)
extras.COMMANDS["measure"] = (lambda sub, common: common(sub.add_parser("measure")), lambda paths, args: helper_of_extra.CODE)
checks.CHECKS.append(checks.Check("size", {"size": lambda value: "size is wrong" if value.get("bad") else None},
                                  lambda contract, harness, run_dir: {"failures": [], "size": harness["size"]}, lambda found: "sized"))
'''


@pytest.fixture
def extra(tmp_path, monkeypatch):
    """An extra folder with a config, its parent, data and a module, and the tool's lists as they were afterwards."""
    folder = tmp_path / "kept elsewhere"
    for name, text in {"configs/deep.toml": 'extends = ["shallow"]\n[run]\ntimeout_s = 7\n', "configs/shallow.toml": 'extends = ["base"]\n',
                       "configs/quick.toml": "[run]\ntimeout_s = 1\n", "data/thing/a.txt": "a", "cstest/extra_meter.py": MODULE,
                       "cstest/helper_of_extra.py": "CODE = 5\n"}.items():
        (folder / name).parent.mkdir(parents=True, exist_ok=True)
        (folder / name).write_text(text, encoding="utf-8")
    monkeypatch.setattr(extras, "FOLDERS", [])
    monkeypatch.setattr(extras, "HARNESS", [])
    monkeypatch.setattr(extras, "RECORDERS", [])
    monkeypatch.setattr(extras, "COMMANDS", {})
    monkeypatch.setattr(checks, "CHECKS", list(checks.CHECKS))
    monkeypatch.setattr(cstest, "__path__", list(cstest.__path__))
    monkeypatch.setitem(config.FIXED, "run", dict(config.FIXED["run"]))
    yield folder
    for name in ("extra_meter", "helper_of_extra"):
        sys.modules.pop(f"cstest.{name}", None)


def test_a_config_named_by_its_path_brings_its_folder(extra):
    contract, harness = resolve(f"native-vulkan+{extra / 'configs' / 'deep.toml'}")
    assert contract["name"] == "native-vulkan+deep" and harness["timeout_s"] == 7
    # What it extends: the tool's own base, and shallow beside it.
    assert harness["autoload_save"] and extras.data_folder("thing") == extra / "data" / "thing"
    assert extras.data_folder("../configs") is None and extras.data_folder("nothing") is None


def test_the_tools_own_configs_win(extra):
    extras.add(extra)
    assert resolve("deep")[1]["timeout_s"] == 7
    assert resolve("quick")[1]["timeout_s"] != 1


def test_folders_come_from_the_environment(extra, monkeypatch):
    monkeypatch.setenv("CS_TEST_EXTRA", str(extra))
    extras.add_from_settings()
    assert extras.FOLDERS == [extra.resolve()]


def test_a_module_adds_keys_checks_recorders_and_commands(extra, fake, game):  # noqa: F811
    with pytest.raises(ConfigError, match="unknown key 'run.meter'"):
        resolve("quick", ["run.meter=true"])
    extras.add(extra)
    with pytest.raises(ConfigError, match="size is wrong"):
        resolve("quick", ["expect.size={bad=true}"])
    result = runner.run(fake, "quick", ["run.meter=true", "expect.size={least=2}"], stage="p35", log=lambda *_: None)
    assert result["outcome"] == "inconclusive" and "too much" in result["reason"]
    assert result["meter"]["calls"][-2:] == ["stop", "finish"] and result["meter"]["calls"][0] == "poll"
    assert result["size"]["size"] == {"least": 2}
    assert "(sized)" in result["summary"] and result["summary"].endswith("metered")
    result = runner.run(fake, "quick", [], stage="p35", log=lambda *_: None)
    assert result["outcome"] == "passed" and "meter" not in result
    assert extras.COMMANDS["measure"][1](fake, None) == 5
