import pytest

from cstest.config import ConfigError, load_file, resolve
from cstest.steps import parse


def test_a_line_is_a_step():
    assert parse('''
        # A comment.
        world-ready      console coc Riverwood   # another
        +20              [wait=elapsed wait_s=6] shot river
        world-ready+60   call org.rebuild
        +1               [await=adopted] exit
    ''') == [
        {"at": "world-ready", "frames": 0, "do": "console", "arg": "coc Riverwood"},
        {"at": "previous", "frames": 20, "do": "shot", "wait": "elapsed", "wait_s": 6, "arg": "river"},
        {"at": "world-ready", "frames": 60, "do": "call", "arg": "org.rebuild"},
        {"at": "previous", "frames": 1, "do": "exit", "await": "adopted"},
    ]


def test_arguments_are_the_rest_of_the_line():
    assert parse('+1 setting Upscaling={"a": false, "b": [1, 2]}')[0]["arg"] == 'Upscaling={"a": false, "b": [1, 2]}'
    assert parse('+1 setting "a #1 "  # quoted')[0]["arg"] == "a #1 "
    assert parse("+1 org:x=a#b")[0] == {"at": "previous", "frames": 1, "do": "org:x=a#b"}


def test_macros_stand_for_console_steps():
    pin = parse("world-ready+5 pin SkyrimClear 13")
    assert [(s["at"], s["frames"], s["arg"]) for s in pin] == [
        ("world-ready", 5, "tgm"), ("previous", 1, "tai"), ("previous", 1, "tcai"), ("previous", 1, "set timescale to 0"),
        ("previous", 1, "set gamehour to 13"), ("previous", 1, "SkyrimClear"), ("previous", 1, "player.restoreav health 1000"),
        ("previous", 30, "Tutorial Menu=hide")]
    assert [s["do"] for s in pin[5:]] == ["weather", "console", "menu"]
    assert len(parse("+1 pin")) == 6
    assert [(s["frames"], s["arg"]) for s in parse("+60 moveto 1 -2 3.5 look+8 12 0")] == [
        (60, "player.setpos x 1"), (1, "player.setpos y -2"), (1, "player.setpos z 3.5"), (8, "player.setangle x 12"), (1, "player.setangle z 0")]
    assert parse("+2 moveto 1 2 3 look 4 5") == parse("+2 moveto 1 2 3\n+1 face 4 5")


@pytest.mark.parametrize("line", ["shot start", "+1", "+1 [speed=2] shot a", "+1 [wait_s=x] shot a", "+1 pin SkyrimClear", "+1 moveto 1 2",
                                  "+1 face 1", "+1 [wait=settled] face 1 2", '+1 shot "a" b'])
def test_a_wrong_line_is_named(line):
    with pytest.raises(ValueError, match="line 2"):
        parse(f"world-ready exit\n{line}")


def test_both_forms_load_the_same(tmp_path):
    (tmp_path / "a.toml").write_text('steps = """\nworld-ready+3 shot a\n"""\n[first]\nsteps = """\nmain-menu console qqq\n"""\n', encoding="utf-8")
    (tmp_path / "b.toml").write_text('[[steps]]\nat = "world-ready"\nframes = 3\ndo = "shot"\narg = "a"\n'
                                     '[[first.steps]]\nat = "main-menu"\ndo = "console"\narg = "qqq"\n', encoding="utf-8")
    a, b = (resolve(name, config_dir=tmp_path) for name in "ab")
    assert a[0]["steps"] == b[0]["steps"] and a[1]["first"] == b[1]["first"]
    (tmp_path / "c.toml").write_text('steps = """\nsoon shot a\n"""\n', encoding="utf-8")
    with pytest.raises(ConfigError, match="c.toml"):
        load_file(tmp_path / "c.toml")
