"""Resolves a test configuration: extends, "a+b" composition, --set, the schema check, the flat JSON.

The result's contract part is what the game reads (docs/development/testing.md). The "harness" part is
only for cs-test: the build to stage, the mods to turn off, the run's own limits.
"""

import copy
import re
import tomllib
from pathlib import Path

from . import checks, extras
from .paths import CONFIG_DIR
from .schema import ConfigError
from .steps import MILESTONES, parse as parse_steps

WAITS = ("settled", "shaders", "reload", "defines", "nvperf", "pass-capture", "capture-recording", "capture-done", "capture-cancelled", "vram-settled", "holders-released", "rayscene", "rayprobe", "elapsed")
DEFAULT_TIMEOUTS = {"launch": 60, "compile": 600, "load": 120, "step_wait": 60}

# Tables with fixed fields, and each field's type.
FIXED = {
    # run.exclusive: the run takes every lab slot, so no other game runs beside it (timing, frame generation, focus).
    # run.affinity: the game runs on its first N CPUs (a low-core simulation; 0: all).
    # run.timing: a timing run. It takes the lab's timing hold for its length, so lab builds wait (holds.py).
    # run.interactive: a person plays the run. Once the world is ready, run.timeout_s and run.stall_s no longer end it, and the
    # game closing is its end (passed), not a crash.
    "run": {"timeout_s": int, "label": str, "stall_s": int, "exclusive": bool, "affinity": int, "timing": bool,
            "interactive": bool},
    # build.cs_off: the slot gets no staged build (no Community Shaders, no DXVK: the game's own D3D11). Steps, shots and the
    # status file are CS's, so the run only waits build.cs_off_s seconds after the lab helper's data-loaded, then ends the game
    # and keeps every SKSE log: a load check for other mods.
    "build": {"stage": str, "shader_cache": str, "cs_off": bool, "cs_off_s": int},
    # game.data_files: folders under tools/cs-test/data copied into the slot's Data for the run only (test-only assets).
    # game.god_mode: a console "tgm" at world-ready before the config's own world-ready steps (see god_mode_steps).
    # game.survival_prompt: whether Survival Mode may ask "Enable Survival Mode?" in a new game (see lab.skip_survival_prompt).
    # game.mods_on: MO2 mods the profile leaves disabled, put on top of the enabled ones for the run only. Their plugins go into
    # the slot's plugins.txt after the profile's own, for the run only.
    # game.autoload_save: the save "autoload" loads (empty: the lab character's newest).
    # first: a session of its own before the run's, in the same slot, for what a game finds of the one before it. It is the same game with
    # first.env on top and first.steps for steps, and it may end in any way: by itself, or killed once its log holds first.kill_at_log.
    # The run's checks are the second game's.
    "game": {"save": str, "cell": str, "mods_off": list, "mods_on": list, "autoload_mod": str, "autoload_save": str, "uncapped": bool,
             "data_files": list, "god_mode": bool, "survival_prompt": bool},
    "timeouts": {"launch": int, "compile": int, "load": int, "step_wait": int},
    # expect.shot_refs: the shots compared with their kept references after a passed run (shotref.py).
    # expect.log: texts that must each be in the run's logs or a mod's (skse/); expect.no_log: texts that must not be in the run's.
    # expect.focus_windows: classes of windows a mod in the run opens, which may take the focus in a background run (cursor.py).
    # The game's own window still may not. The tables of the checks in checks.py go here too.
    "expect": {"reach": str, "shots": list, "no_log": list, "log": list, "live_frames": int, "graph_frames": dict, "shot_refs": list,
               "focus_windows": list},
    # fly: replays part of a config's "fly" step (a segment; see fly_steps). fly.segment = N flies segment N of fly.segment_s
    # seconds of flight (default 20); fly.from_s and fly.for_s give the start and length directly; fly.settle_s is the wait at
    # the segment's start once its land is attached (default 10). cstest.flightpath maps a run's events back to a segment.
    "fly": {"segment": int, "segment_s": float, "from_s": float, "for_s": float, "settle_s": float},
}
STEP_FIELDS = {"at": str, "frames": int, "do": str, "arg": str, "wait": str, "wait_s": int, "await": str}
AWAITS = ("adopted",)
# A call step's arg: <owner>.<name> or <owner>.<name>=<arg>.
CALL_ARG = re.compile(r"[A-Za-z0-9_-]+\.[A-Za-z0-9_-]+(=.*)?", re.DOTALL)
# A burst step's arg: <name>:<count>[:grid].
BURST_ARG = re.compile(r"[A-Za-z0-9_-]+:[0-9]+(:grid)?(@[A-Za-z0-9_]+)?")
# A flicker-scope step's arg: <name>[:key[=value]]... (src/FlickerScope/Commands.cpp checks the keys).
SCOPE_ARG = re.compile(r"[A-Za-z0-9_-]+(:[a-z]+(=[A-Za-z0-9_.]+)?)*")
# A flicker-watch step's arg: <name>[:<threshold>].
WATCH_ARG = re.compile(r"[A-Za-z0-9_-]+(?::(?P<threshold>[0-9]+(?:\.[0-9]+)?))?(?::record)?")
GRAPH_FRAMES_FIELDS = ("min",)
# Tables taken as they are. saved_settings goes into the saved settings file for one run, prefs_ini into the profile's
# SkyrimPrefs.ini and game_ini into its Skyrim.ini (harness part, not the contract).
RAW_TABLES = ("env", "dclf_ini", "saved_settings", "prefs_ini", "game_ini", "first")
FIRST = {"env": dict, "steps": list, "kill_at_log": str, "timeout_s": int}


def parse_value(text):
    """A --set value: TOML when it parses (true, 12, "x", [..], {..}), otherwise the text itself."""
    try:
        return tomllib.loads(f"v = {text}")["v"]
    except tomllib.TOMLDecodeError:
        return text


def find_config(name, config_dir=CONFIG_DIR):
    path = Path(name)
    if path.suffix == ".toml" and path.exists():
        extras.add_for_config(path)
        return path
    candidate = Path(config_dir) / f"{name}.toml"
    if not candidate.exists():
        if extra := extras.find_config(name):
            return extra
        known = ", ".join(sorted(p.stem for p in Path(config_dir).glob("*.toml")))
        raise ConfigError(f"no config '{name}' in {config_dir} (known: {known})")
    return candidate


def load_file(path):
    try:
        with open(path, "rb") as f:
            data = tomllib.load(f)
        # A text of one step a line, or [[steps]] tables.
        for table in (data, data.get("first", {})):
            if isinstance(table.get("steps"), str):
                table["steps"] = parse_steps(table["steps"])
        return data
    except ValueError as error:  # TOMLDecodeError is one
        raise ConfigError(f"{path}: {error}") from error


def linearize(names, config_dir=CONFIG_DIR, seen=None, chain=()):
    """Every file the names pull in, each once, parents before the files that extend them."""
    seen = [] if seen is None else seen
    for name in names:
        path = find_config(name, config_dir)
        key = path.resolve()
        if key in chain:
            raise ConfigError(f"extends loop: {' -> '.join(p.stem for p in chain)} -> {path.stem}")
        if any(key == s for s, _ in seen):
            continue
        data = load_file(path)
        extends = data.get("extends", [])
        if isinstance(extends, str):
            extends = [extends]
        linearize(extends, config_dir, seen, chain + (key,))
        if not any(key == s for s, _ in seen):
            seen.append((key, data))
    return seen


def merge(into, layer):
    """Tables merge key by key; everything else (values, arrays, steps) is replaced."""
    for key, value in layer.items():
        if key == "extends":
            continue
        if isinstance(value, dict) and isinstance(into.get(key), dict):
            merge(into[key], value)
        else:
            into[key] = copy.deepcopy(value)
    return into


def apply_set(merged, assignment, schema):
    """One --set k=v. A k with "*" sets every sweep key it matches."""
    if "=" not in assignment:
        raise ConfigError(f"--set '{assignment}' is not key=value")
    key, text = assignment.split("=", 1)
    key = key.strip()
    value = parse_value(text.strip())
    if "." not in key:
        if key != "steps":
            raise ConfigError(f"--set '{key}': name a table and key, such as dclf.cull or run.timeout_s")
        merged["steps"] = value
        return
    table, name = key.split(".", 1)
    if table in FIXED or table in RAW_TABLES:
        merged.setdefault(table, {})[name] = value
        return
    for full in schema.expand(key):
        t, n = full.split(".", 1)
        merged.setdefault(t, {})[n] = value


def generates_frames(steps, saved_settings):
    """Whether the run turns frame generation on, with an fg step or a saved setting."""
    if any(s.get("do") == "fg" and s.get("arg") != "off" for s in steps):
        return True
    return any(isinstance(values, dict) and bool(values.get("frameGeneration", False)) for values in saved_settings.values())


def check_fixed(merged):
    limits = checks.limits()
    for table, fields in FIXED.items():
        if table == "expect":
            fields = {**fields, **dict.fromkeys(limits, dict)}
        section = merged.get(table, {})
        if not isinstance(section, dict):
            raise ConfigError(f"[{table}] must be a table")
        for name, value in section.items():
            if name not in fields:
                raise ConfigError(f"unknown key '{table}.{name}' (known: {', '.join(fields)})")
            want = fields[name]
            if want is float and (isinstance(value, bool) or not isinstance(value, (int, float)) or value < 0):
                raise ConfigError(f"{table}.{name} takes a number of at least 0, not {value!r}")
            if want is int and (isinstance(value, bool) or not isinstance(value, int)):
                raise ConfigError(f"{table}.{name} takes a whole number, not {value!r}")
            if want is str and not isinstance(value, str):
                raise ConfigError(f"{table}.{name} takes a string, not {value!r}")
            if want is list and not (isinstance(value, list) and all(isinstance(v, str) for v in value)):
                raise ConfigError(f"{table}.{name} takes a list of strings, not {value!r}")
            if want is dict and not isinstance(value, dict):
                raise ConfigError(f"{table}.{name} must be a table, not {value!r}")
    shader_cache = merged.get("build", {}).get("shader_cache", "warm")
    if shader_cache not in ("warm", "cold", "private"):
        raise ConfigError(f"build.shader_cache takes warm, cold or private, not {shader_cache!r}")
    live = merged.get("expect", {}).get("live_frames", 0)
    if live < 0:
        raise ConfigError(f"expect.live_frames takes a whole number of at least 0, not {live!r}")
    reach = merged.get("expect", {}).get("reach", "")
    if reach and reach not in MILESTONES:
        raise ConfigError(f"expect.reach takes a milestone ({', '.join(MILESTONES)}), not {reach!r}")
    check_graph_frames(merged.get("expect", {}).get("graph_frames", {}))
    for table, wrong in limits.items():
        if error := wrong(merged.get("expect", {}).get(table, {})):
            raise ConfigError(error)
    affinity = merged.get("run", {}).get("affinity", 0)
    if affinity < 0:
        raise ConfigError(f"run.affinity takes a whole number of at least 0 (0: every CPU), not {affinity!r}")
    saved = merged.get("saved_settings", {})
    if not isinstance(saved, dict):
        raise ConfigError("[saved_settings] must be a table")
    for section, value in saved.items():
        if not isinstance(value, dict):
            raise ConfigError(f"saved_settings.{section} must be a table (a section of the settings file), not {value!r}")
    for table, file in (("prefs_ini", "SkyrimPrefs.ini"), ("game_ini", "Skyrim.ini")):
        values = merged.get(table, {})
        if not isinstance(values, dict):
            raise ConfigError(f"[{table}] must be a table")
        for section, value in values.items():
            if not isinstance(value, dict):
                raise ConfigError(f"{table}.{section} must be a table (a section of {file}), not {value!r}")
            for key, setting in value.items():
                if not isinstance(setting, (bool, int, float, str)):
                    raise ConfigError(f"{table}.{section}.{key} takes a bool, number or string, not {setting!r}")


def check_graph_frames(graph):
    """expect.graph_frames: min maps a client id to the frames it must run on the graph."""
    for name in graph:
        if name not in GRAPH_FRAMES_FIELDS:
            raise ConfigError(f"unknown key 'expect.graph_frames.{name}' (known: {', '.join(GRAPH_FRAMES_FIELDS)})")
    minimum = graph.get("min", {})
    if not isinstance(minimum, dict):
        raise ConfigError(f"expect.graph_frames.min must be a table of client id = frames, not {minimum!r}")
    for client, frames in minimum.items():
        if isinstance(frames, bool) or not isinstance(frames, int) or frames < 1:
            raise ConfigError(f"expect.graph_frames.min.{client} takes a whole number of at least 1, not {frames!r}")


def fly_steps(steps, fly):
    """The [fly] table applied to the config's "fly" steps: :from=, :for= and :settle= options on their arg (Testing's "fly" command
    warps to the flight time from=, settles, flies for= seconds of flight and gives its signal). fly.segment = N is from_s = N *
    segment_s with for_s = segment_s, unless they are given. Nothing changes without the table."""
    if not fly:
        return steps
    if "segment" in fly and "from_s" in fly:
        raise ConfigError("fly.segment and fly.from_s both give the start: keep one")
    length = float(fly.get("segment_s", 20))
    if length <= 0:
        raise ConfigError("fly.segment_s takes a number above 0")
    start = fly["segment"] * length if "segment" in fly else fly.get("from_s")
    duration = fly.get("for_s", length if "segment" in fly else None)
    options = []
    if start:
        options.append(f"from={start:g}")
    if duration:
        options.append(f"for={duration:g}")
    if "settle_s" in fly:
        options.append(f"settle={fly['settle_s']:g}")
    if not options:
        return steps
    flights = [i for i, step in enumerate(steps) if step["do"] == "fly"]
    if not flights:
        raise ConfigError("[fly] is set but the config has no fly step")
    out = [dict(step) for step in steps]
    for i in flights:
        out[i]["arg"] = out[i]["arg"] + "".join(":" + o for o in options)
    return out


def god_mode_steps(steps, reach):
    """Puts a console "tgm" at world-ready, frame 0, before the first step anchored at world-ready, so the player cannot be hurt
    (the save starts in combat, and the low-health effect spoils shots). A step anchors to the first occurrence of its milestone at
    or after the previous step ran, so the config's own world-ready steps keep the same load. Configs that send tgm themselves
    keep theirs, since a second one turns god mode off. With no step at world-ready the run gets one only if it has no steps and
    expects world-ready; otherwise a step waiting for a milestone that never comes would fail the run."""
    if any(step["do"] == "console" and step["arg"].strip().lower() == "tgm" for step in steps):
        return steps
    return first_console_step(steps, reach, "tgm")


def survival_prompt_steps(steps, reach):
    """Marks Survival Mode's "Enable Survival Mode?" as already asked, at world-ready. A save carries its own value of the global,
    which replaces the one lab.skip_survival_prompt writes into the plugin. Without Survival Mode the console only prints an error."""
    return first_console_step(steps, reach, "set Survival_PlayerHasBeenPrompted to 1")


def first_console_step(steps, reach, command):
    """Puts a console command at world-ready, frame 0, before the first step anchored there."""
    added = {"at": "world-ready", "frames": 0, "do": "console", "arg": command}
    for i, step in enumerate(steps):
        if step["at"] == "world-ready":
            return steps[:i] + [added] + steps[i:]
    if not steps and reach == "world-ready":
        return [added]
    return steps


def check_steps(steps):
    if not isinstance(steps, list):
        raise ConfigError("steps must be a list of tables")
    out = []
    for i, step in enumerate(steps):
        if not isinstance(step, dict):
            raise ConfigError(f"step {i + 1} must be a table")
        for name, value in step.items():
            if name not in STEP_FIELDS:
                raise ConfigError(f"step {i + 1}: unknown key '{name}' (known: {', '.join(STEP_FIELDS)})")
            want = STEP_FIELDS[name]
            if want is int and (isinstance(value, bool) or not isinstance(value, int) or value < 0):
                raise ConfigError(f"step {i + 1}: {name} takes a whole number of at least 0, not {value!r}")
            if want is str and not isinstance(value, str):
                raise ConfigError(f"step {i + 1}: {name} takes a string, not {value!r}")
        if not step.get("do"):
            raise ConfigError(f"step {i + 1} has no 'do'")
        at = step.get("at", "previous")
        if at not in MILESTONES and at != "previous":
            raise ConfigError(f"step {i + 1}: at takes a milestone or 'previous', not {at!r}")
        if i == 0 and at == "previous":
            raise ConfigError("step 1 cannot be at 'previous': anchor it to a milestone")
        wait = step.get("wait")
        if wait is not None and wait not in WAITS and not (wait.startswith("signal:") and wait[7:].isdigit()):
            raise ConfigError(f"step {i + 1}: wait takes {', '.join(WAITS)} or signal:<n>, not {wait!r}")
        if wait == "elapsed" and not step.get("wait_s"):
            raise ConfigError(f"step {i + 1}: wait 'elapsed' is a pause of wait_s seconds; give wait_s")
        awaited = step.get("await")
        if awaited is not None and awaited not in AWAITS:
            raise ConfigError(f"step {i + 1}: await takes {', '.join(AWAITS)}, not {awaited!r}")
        if step["do"] == "call" and not CALL_ARG.fullmatch(step.get("arg", "")):
            raise ConfigError(f"step {i + 1}: call takes <owner>.<name> or <owner>.<name>=<arg>, not {step.get('arg', '')!r}")
        if step["do"] == "burst" and not (BURST_ARG.fullmatch(step.get("arg", "")) and 3 <= int(step["arg"].split("@")[0].split(":")[1]) <= 600):
            raise ConfigError(f"step {i + 1}: burst takes <name>:<count>[:grid][@<target>] with a count of 3-600, not {step.get('arg', '')!r}")
        if step["do"] == "burst" and any(earlier.get("do") == "flicker-watch" for earlier in steps[:i]):
            raise ConfigError(f"step {i + 1}: a burst cannot follow a flicker-watch, which holds the Presents until the game exits")
        watch = WATCH_ARG.fullmatch(step.get("arg", "")) if step["do"] == "flicker-watch" else None
        if step["do"] == "flicker-watch" and not (watch and 1 <= float(watch["threshold"] or 20) <= 255):
            raise ConfigError(f"step {i + 1}: flicker-watch takes <name>[:<threshold>][:record] with a threshold of 1-255, not {step.get('arg', '')!r}")
        if step["do"] == "flicker-scope" and not SCOPE_ARG.fullmatch(step.get("arg", "")):
            raise ConfigError(f"step {i + 1}: flicker-scope takes <name>[:key[=value]]..., not {step.get('arg', '')!r}")
        normal = {"at": at, "frames": step.get("frames", 0), "do": step["do"], "arg": step.get("arg", "")}
        for optional in ("wait", "wait_s", "await"):
            if optional in step:
                normal[optional] = step[optional]
        out.append(normal)
    return out


def first_session(first, schema):
    """[first] checked and complete, or {} when the config has none."""
    if not first:
        return {}
    for name, value in first.items():
        if name not in FIRST:
            raise ConfigError(f"unknown key 'first.{name}' (known: {', '.join(FIRST)})")
        if isinstance(value, bool) or not isinstance(value, FIRST[name]):
            raise ConfigError(f"first.{name} takes a {FIRST[name].__name__}, not {value!r}")
    env = {}
    for var, value in first.get("env", {}).items():
        if not schema.env_allowed(var):
            raise ConfigError(f"unknown switch [first.env] {var}")
        env[var] = "1" if value is True else "0" if value is False else str(value)
    return {"env": env, "steps": check_steps(first.get("steps", [])), "kill_at_log": first.get("kill_at_log", ""),
            "timeout_s": first.get("timeout_s", 180)}


def flatten(merged, schema, name):
    """The merged tables as the game's JSON (contract) and the harness's own part."""
    known_tables = set(FIXED) | set(RAW_TABLES) | {"steps", "features"} | set(schema.tables())
    for table in merged:
        if table not in known_tables:
            raise ConfigError(f"unknown table [{table}]")
    check_fixed(merged)

    env, origin = {}, {}
    features_disabled = []
    features_enabled = []
    typed = []
    for table in sorted(merged):
        if table in FIXED or table in RAW_TABLES or table == "steps":
            continue
        section = merged[table]
        if not isinstance(section, dict):
            raise ConfigError(f"[{table}] must be a table")
        for key, value in section.items():
            full = f"{table}.{key}"
            if schema.get(full) is None:
                raise ConfigError(f"unknown key '{full}'{schema.suggest(full)}")
            typed.append((full, value))

    # Presets first, so explicit keys win over the lines they expand to.
    for full, value in typed:
        if schema.get(full).get("type") == "preset":
            for var, text in schema.preset(full, value).items():
                env[var] = text
                origin[var] = full
    for full, value in typed:
        entry = schema.get(full)
        if entry.get("type") == "preset":
            continue
        if full.startswith("features."):
            if not isinstance(value, bool):
                raise ConfigError(f"{full} takes true or false, not {value!r}")
            # Set true, a feature loads even when the saved "Disable at Boot" settings disable it.
            (features_enabled if value else features_disabled).append(full.split(".", 1)[1])
            continue
        if entry.get("use_instead"):
            raise ConfigError(f"{full}: write {entry['use_instead']} instead")
        var = entry["env"]
        env[var] = schema.convert(full, value)
        origin[var] = full

    for var, value in merged.get("env", {}).items():
        if not schema.env_allowed(var):
            raise ConfigError(f"unknown switch [env] {var}: add it to src/Utils/SwitchTable.h and regenerate switches.json, or fix the name")
        key = schema.by_env.get(var)
        if key and schema.get(key).get("use_instead"):
            raise ConfigError(f"[env] {var}: write {schema.get(key)['use_instead']} instead")
        if var in origin:
            raise ConfigError(f"{var} is set by {origin[var]} and by [env]: keep one")
        if isinstance(value, bool):
            value = "1" if value else "0"
        env[var] = str(value)
        origin[var] = "env"

    dclf_ini = {}
    for var, value in merged.get("dclf_ini", {}).items():
        if not schema.env_allowed(var):
            raise ConfigError(f"unknown switch [dclf_ini] {var}")
        dclf_ini[var] = "1" if value is True else "0" if value is False else str(value)

    game = merged.get("game", {})
    timeouts = dict(DEFAULT_TIMEOUTS)
    timeouts.update(merged.get("timeouts", {}))
    expect = merged.get("expect", {})
    graph = expect.get("graph_frames", {})
    # Empty when the config asks nothing of the graph, so the harness skips the check.
    graph_frames = {"min": dict(graph.get("min", {}))} if graph.get("min") else {}
    run = merged.get("run", {})
    build = merged.get("build", {})
    steps = fly_steps(check_steps(merged.get("steps", [])), merged.get("fly", {}))
    if game.get("god_mode", False):
        steps = god_mode_steps(steps, expect.get("reach", ""))
    # Only a run with steps of its own: an added step must not turn a plain run into a scripted one.
    if steps and not game.get("survival_prompt", True):
        steps = survival_prompt_steps(steps, expect.get("reach", ""))
    contract = {
        "version": 1,
        "name": name,
        "run_id": "",
        "run_dir": "",
        "env": dict(sorted(env.items())),
        "features_disabled": sorted(set(features_disabled)),
        "features_enabled": sorted(set(features_enabled)),
        "dclf_ini": dclf_ini,
        # save = "none": no save; the steps start the game themselves (a console coc at main-menu).
        "game": {"save": "" if game.get("save") == "none" else game.get("save", "autoload"), "cell": game.get("cell", "")},
        "timeouts": timeouts,
        "steps": steps,
        "expect": {"reach": expect.get("reach", ""), "shots": list(expect.get("shots", [])), "no_log": list(expect.get("no_log", [])),
                   "log": list(expect.get("log", [])),
                   "live_frames": expect.get("live_frames", 0), "graph_frames": graph_frames},
    }
    # A named save: the autoload mod would load its own save first, so it is turned off too.
    mods_off = list(game.get("mods_off", []))
    autoload_mod = game.get("autoload_mod", "")
    autoload_off = game.get("save", "autoload") != "autoload" and bool(autoload_mod)
    if autoload_off and autoload_mod not in mods_off:
        mods_off.append(autoload_mod)
    uncapped = bool(game.get("uncapped", False))
    harness = {
        "stage": build.get("stage", ""),
        "shader_cache": build.get("shader_cache", "warm"),
        "cs_off": bool(build.get("cs_off", False)),
        "cs_off_s": build.get("cs_off_s", 60),
        "mods_off": mods_off,
        "mods_on": list(game.get("mods_on", [])),
        "uncapped": uncapped,
        "data_files": list(game.get("data_files", [])),
        "survival_prompt": bool(game.get("survival_prompt", False)),
        # An uncapped run is exclusive too: other games would take GPU and CPU time from it.
        "exclusive": bool(run.get("exclusive", False)) or uncapped,
        # Only one run of each of these kinds goes at a time (lab.take_slots).
        "frame_gen": generates_frames(steps, merged.get("saved_settings", {})),
        "timing": bool(run.get("timing", False)),
        "affinity": run.get("affinity", 0),
        "autoload_off": autoload_mod if autoload_off else "",
        "autoload_save": game.get("autoload_save", ""),
        "saved_settings": copy.deepcopy(merged.get("saved_settings", {})),
        "prefs_ini": copy.deepcopy(merged.get("prefs_ini", {})),
        "game_ini": copy.deepcopy(merged.get("game_ini", {})),
        "timeout_s": run.get("timeout_s", 600),
        "stall_s": run.get("stall_s", 90),
        "interactive": bool(run.get("interactive", False)),
        "label": run.get("label", ""),
        "shot_refs": list(expect.get("shot_refs", [])),
        "focus_windows": list(expect.get("focus_windows", [])),
        **{table: dict(expect.get(table, {})) for table in checks.limits()},
        "first": first_session(merged.get("first", {}), schema),
        "origin": dict(sorted(origin.items())),
    }
    for extend in extras.HARNESS:
        extend(merged, contract, harness)
    return contract, harness


def resolve(spec, sets=(), schema=None, config_dir=CONFIG_DIR, label=None):
    """Resolves "a+b" plus --set assignments. Returns (contract, harness)."""
    if schema is None:
        from .schema import load_schema

        schema = load_schema()
    names = [n for n in spec.split("+") if n]
    if not names:
        raise ConfigError("no config named")
    merged = {}
    for _, data in linearize(names, config_dir):
        merge(merged, data)
    for assignment in sets:
        apply_set(merged, assignment, schema)
    if label is not None:
        merged.setdefault("run", {})["label"] = label
    return flatten(merged, schema, "+".join(Path(n).stem for n in names))


def diff(base, other, prefix=""):
    """Flat differences between two resolved dicts: [(path, base value, other value)]."""
    out = []
    keys = list(dict.fromkeys(list(base) + list(other))) if isinstance(base, dict) and isinstance(other, dict) else []
    if not keys:
        if base != other:
            out.append((prefix, base, other))
        return out
    for key in keys:
        if key in ("name", "run_id", "run_dir", "origin"):
            continue
        a, b = base.get(key, None), other.get(key, None)
        path = f"{prefix}.{key}" if prefix else key
        if isinstance(a, dict) and isinstance(b, dict):
            out.extend(diff(a, b, path))
        elif a != b:
            out.append((path, a, b))
    return out

