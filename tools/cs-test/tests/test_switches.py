import pytest

from cstest.commands import sweep_plan
from cstest.switches import ConfigError, Switches


def test_the_game_table_and_features_are_read():
    switches = Switches.load()
    assert switches.known("CS_DCLF_CULL") and switches.known("DXVK_HUD") and not switches.known("CS_NO_SUCH_SWITCH")
    assert "Upscaling" in switches.features and "Skylighting" in switches.features


def test_a_sweep_varies_features_and_switches():
    switches = Switches(["CS_ONE"], (), ["Upscaling", "Skylighting"])
    plan = sweep_plan(switches, ["features.*=false"], ["features.*,CS_ONE", "features.Upscaling"], "on-one")
    assert plan == [
        ("base", ["features.*=false"]),
        ("Skylighting", ["features.*=false", "features.Skylighting=true"]),
        ("Upscaling", ["features.*=false", "features.Upscaling=true"]),
        ("CS-ONE", ["features.*=false", "env.CS_ONE=true"]),
    ]
    with pytest.raises(ConfigError, match="names no keys"):
        sweep_plan(switches, [], [","], "on-one")
    with pytest.raises(ConfigError, match="unknown key 'features.Upscalin'"):
        sweep_plan(switches, [], ["features.Upscalin"], "on-one")
