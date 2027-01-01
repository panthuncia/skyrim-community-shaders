"""The text form of a config's steps: one step a line.

    world-ready     pin SkyrimClear 13                  # 8 steps: see _pin
    +20             console coc Riverwood
    world-ready+60  moveto 19300 -45300 -80 look 12 0    # 5 steps: see _moveto
    +1              setting Upscaling.qualityMode=0
    +1              [wait=elapsed wait_s=6] shot river

<when> [options] <command> <argument>. When: "+N", N frames after the step before, or a milestone, alone or with +N. The options are a
step table's wait, wait_s, await and drawn. The argument is the rest of the line; one that starts or ends with a space, starts with a quote or
holds " #" is written as a JSON string. "#" after a space starts a comment. pin, moveto and face stand for several console steps, the
first at the line's own time.
"""

import json
import re

# pipelines-ready: DCLF's startup pipeline step built and saved. It runs behind the main menu, and the first load waits for it.
MILESTONES = ["plugin", "data-loaded", "shaders-ready", "main-menu", "pipelines-ready", "load-start", "loading-screen", "held-frame", "world-ready"]
LINE = re.compile(r"(?:(?P<at>[a-z][a-z-]*)(?:\+(?P<after>\d+))?|\+(?P<frames>\d+))\s+(?:\[(?P<options>[^\]]*)\]\s*)?(?P<do>[^\s\[\"]\S*)(?:\s+(?P<arg>.*))?")
COMMENT = re.compile(r"(?:^|\s)#")
MACROS = ("pin", "moveto", "face")


def _pin(words):
    """pin [<weather> <hour>]: god mode, AI and combat AI off, time stopped (at that hour, in that weather), full health, and the
    Health Low tutorial closed: it would pause the game and cover the shot."""
    if len(words) not in (0, 2):
        raise ValueError("pin takes nothing, or a weather and an hour")
    steps = [(0, "console", "tgm"), (1, "console", "tai"), (1, "console", "tcai"), (1, "console", "set timescale to 0")]
    if words:
        steps += [(1, "console", f"set gamehour to {words[1]}"), (1, "weather", words[0])]
    return steps + [(1, "console", "player.restoreav health 1000"), (30, "menu", "Tutorial Menu=hide")]


def _face(words, after=0):
    if len(words) != 2:
        raise ValueError("face takes a pitch and a heading")
    return [(after, "console", f"player.setangle x {words[0]}"), (1, "console", f"player.setangle z {words[1]}")]


def _moveto(words):
    """moveto <x> <y> <z> [look[+N] <pitch> <heading>]: the player's position, then where they look (N frames later, default 1)."""
    look = re.fullmatch(r"look(?:\+(\d+))?", words[3]) if len(words) == 6 else None
    if not look and len(words) != 3:
        raise ValueError("moveto takes x y z, then optionally look[+N] and a pitch and a heading")
    steps = [(i > 0, "console", f"player.setpos {axis} {words[i]}") for i, axis in enumerate("xyz")]
    return steps + (_face(words[4:], int(look[1] or 1)) if look else [])


def expand(do, arg):
    """The steps a macro stands for: [(frames after the one before, command, argument)]. The first one's frames are 0."""
    return {"pin": _pin, "moveto": _moveto, "face": _face}[do](arg.split())


def _argument(text):
    """The argument without its comment."""
    if text.startswith('"'):
        value, end = json.JSONDecoder().raw_decode(text)
        rest = text[end:].strip()
        if rest and not rest.startswith("#"):
            raise ValueError(f"text after the quoted argument: {rest}")
        return value
    comment = COMMENT.search(text)
    return (text[:comment.start()] if comment else text).strip()


def parse(text):
    """The step tables a steps text stands for. Raises ValueError, with the line."""
    steps = []
    for number, line in enumerate(text.splitlines(), 1):
        line = line.strip()
        if not line or line.startswith("#"):
            continue
        found = LINE.fullmatch(line)
        try:
            if not found:
                raise ValueError("not '<when> [options] <command> <argument>'")
            if found["at"] and found["at"] not in MILESTONES:
                raise ValueError(f"'{found['at']}' is not a milestone (known: {', '.join(MILESTONES)})")
            step = {"at": found["at"] or "previous", "frames": int(found["frames"] or found["after"] or 0), "do": found["do"]}
            for option in (found["options"] or "").split():
                name, _, value = option.partition("=")
                if name not in ("wait", "wait_s", "await", "drawn") or not value:
                    raise ValueError(f"unknown option '{option}' (known: wait=, wait_s=, await=, drawn=)")
                step[name] = int(value) if name in ("wait_s", "drawn") else value
            arg = _argument(found["arg"] or "")
            if step["do"] not in MACROS:
                steps.append({**step, "arg": arg} if arg else step)
                continue
            if len(step) > 3:
                raise ValueError(f"{step['do']} takes no options")
            for i, (frames, do, value) in enumerate(expand(step["do"], arg)):
                steps.append({**(step if i == 0 else {"at": "previous", "frames": int(frames)}), "do": do, "arg": value})
        except ValueError as error:
            raise ValueError(f"steps, line {number} ({line}): {error}") from error
    return steps
