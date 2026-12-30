#!/usr/bin/env python3
"""Reads a diagnostic capture (CS-Capture-*.zip, or its folder).

    python tools/capture/capture.py summary <zip>           what is wrong or missing. Start here.
    python tools/capture/capture.py passes <zip>            every pass of the frame, in the GPU's order
    python tools/capture/capture.py pass <zip> <name>       one pass: its commands and what it reads and writes
    python tools/capture/capture.py resource <zip> <name>   one resource: its memory, its views and who uses it
    python tools/capture/capture.py contents <zip> [name]   what passes wrote: ranges and NaN counts, with --pictures DIR as images too
    python tools/capture/capture.py pixel <zip> <x> <y>     the object, mesh, draw and material at a pixel of the screenshot, and its trace
    python tools/capture/capture.py mesh <zip> [<x> <y>]    the meshes whose data is wrong, or all that is known of the one at a pixel
    python tools/capture/capture.py trace <zip> <name> <x> <y>
                                                            the passes that wrote a texel, back to what they read, with the values
    python tools/capture/capture.py diff <zip> <zip>        the passes and work commands two frames do not share
    python tools/capture/capture.py diff <zip>              the same for the capture's own two frames: as played, and the anchor
    python tools/capture/capture.py engine <zip> [zip2]     what the game's updates took and waited for, or two captures side by side
    python tools/capture/capture.py memory <zip>            who holds the game's system memory, and how it grew over the session
    python tools/capture/capture.py poses <zip>             the characters' skins, rebuilt at each pose and render: stretched edges, gaps

A name is a whole name, a pattern with * or ?, or a part of one. summary, diff and poses end with 1 when they have findings, trace and pixel
when they find where a NaN starts, and any command with 2 when it cannot read the capture. Needs Python 3.10 or later, and poses needs numpy.
"""

import argparse
import sys

import checks
import contents as texels
import enginewaits
import memory as system_memory
import mesh as meshes
import report
from frame import Capture, CaptureError


def main(argv=None):
    parser = argparse.ArgumentParser(prog="capture.py", description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest="command", required=True)

    def command(name, text, run):
        sub = commands.add_parser(name, help=text)
        sub.add_argument("capture", metavar="zip")
        sub.set_defaults(run=run)
        return sub

    command("summary", "what is wrong or missing", summary)
    sub = command("passes", "every pass, in the GPU's order", passes)
    sub.add_argument("name", nargs="?", help="only passes of this name")
    sub.add_argument("--skipped", action="store_true", help="also those that skipped this frame")
    sub = command("pass", "one pass in full", one_pass)
    sub.add_argument("name")
    sub.add_argument("--barriers", action="store_true", help="also the barriers")
    sub.add_argument("--most", type=int, default=200, metavar="N", help="commands shown a run (default 200)")
    sub = command("resource", "one resource and who uses it", resource)
    sub.add_argument("name")
    sub = command("contents", "what the passes of the copied epochs wrote", contents)
    sub.add_argument("name", nargs="?", help="only passes of this name")
    sub.add_argument("--pictures", metavar="DIR", help="also write the reduced pictures there, as PNG files")
    sub = command("trace", "the passes that wrote a texel, back to what they read", trace)
    sub.add_argument("name")
    sub.add_argument("x", type=int)
    sub.add_argument("y", type=int)
    sub.add_argument("--most", type=int, default=200, metavar="N", help="writes shown (default 200)")
    sub = command("pixel", "what a pixel of the screenshot shows, and its trace", pixel)
    sub.add_argument("x", type=int)
    sub.add_argument("y", type=int)
    sub.add_argument("--most", type=int, default=200, metavar="N", help="writes shown (default 200)")
    sub = command("mesh", "the meshes whose data is wrong, or the one at a pixel of the screenshot", mesh)
    sub.add_argument("x", type=int, nargs="?")
    sub.add_argument("y", type=int, nargs="?")
    sub.add_argument("--mesh", metavar="N", help="a mesh by its number in mesh/meshes.tsv")
    sub = command("diff", "what two frames do not share", diff)
    sub.add_argument("other", metavar="zip2", nargs="?", help="without it: the capture's frame as played against its anchor frame")
    sub.add_argument("--state", action="store_true", help="also compare areas, viewports, scissors and pipelines")
    sub.add_argument("--known", metavar="FILE", help="patterns of passes to leave out, one a line, # for comments")
    sub = command("engine", "what the game's updates took and waited for", engine)
    sub.add_argument("other", metavar="zip2", nargs="?", help="compare the first capture with this one")
    command("memory", "who holds the system memory, and how it grew", memory)
    sub = command("poses", "the characters' skins, rebuilt at each pose and render", poses)
    sub.add_argument("--list", action="store_true", help="also what the file holds")
    sub.add_argument("--actor", type=int, help="only this actor id (see --list)")
    sub.add_argument("--ratio", type=float, default=2.0, help="stretch: edge length over the previous pose's (default 2)")
    sub.add_argument("--units", type=float, default=3.0, help="stretch: and longer than the previous pose's by this many units (default 3)")
    sub.add_argument("--persist", type=float, default=3.0, help="stretch: or this many times its usual length, and 4 --units longer (default 3)")
    sub.add_argument("--seam", type=float, default=2.0, help="seam: units between two skins' copies of a bone (default 2)")
    sub.add_argument("--no-renders", dest="renders", action="store_false", help="don't rebuild each render (faster)")
    sub.add_argument("--limit", type=int, default=40, help="findings to print")
    sub.add_argument("--obj", help="write an OBJ of one actor's skins instead")
    sub.add_argument("--update", type=int, help="--obj: the update")
    sub.add_argument("--stage", help="--obj: the update's pose from this stage (default its last)")
    sub.add_argument("--render", type=int, help="--obj: the render's sequence number instead of an update")
    args = parser.parse_args(argv)
    try:
        found, lines = args.run(args)
    except CaptureError as error:
        print(f"error: {error}", file=sys.stderr)
        return 2
    print("\n".join(lines))
    return 1 if found else 0


# Each command gives (whether there are findings, the lines).


def summary(args):
    return checks.summary(Capture.open(args.capture))


def passes(args):
    return False, report.passes(Capture.open(args.capture).need_frame(), args.name, args.skipped)


def one_pass(args):
    return False, report.one_pass(Capture.open(args.capture).need_frame(), args.name, args.barriers, args.most)


def resource(args):
    return False, report.resource(Capture.open(args.capture).need_frame(), args.name)


def contents(args):
    capture = Capture.open(args.capture)
    lines = report.contents(capture, args.name)
    if args.pictures:
        lines.append(f"{len(report.pictures(capture, args.pictures, args.name))} pictures in {args.pictures}")
    return False, lines


def traced(found):
    return any(origin.nan for origin in found.origins), found.lines


def trace(args):
    found = texels.Contents(Capture.open(args.capture))
    return traced(texels.trace(found, texels.find(found, args.name), args.x, args.y, args.most))


def pixel(args):
    return traced(texels.pixel(Capture.open(args.capture), args.x, args.y, args.most))


def mesh(args):
    if args.x is not None and args.y is None:
        raise CaptureError("give x and y, or neither")
    capture = Capture.open(args.capture)
    if args.mesh:
        return False, meshes.by_number(capture, args.mesh)
    return False, meshes.suspects(capture) if args.y is None else meshes.at_pixel(capture, args.x, args.y)


def diff(args):
    known = []
    if args.known:
        with open(args.known, encoding="utf-8") as file:
            known = [line.split("#", 1)[0].strip() for line in file]
    first = Capture.open(args.capture)
    second = Capture.open(args.other).need_frame() if args.other else first.need_frame(anchor=True)
    return report.diff(first.need_frame(), second, args.state, [k for k in known if k])


def engine(args):
    first = Capture.open(args.capture)
    return False, enginewaits.compare(first, Capture.open(args.other)) if args.other else enginewaits.summary(first)


def memory(args):
    return False, system_memory.summary(Capture.open(args.capture))


def poses(args):
    try:
        import poses as skins
    except ImportError as error:
        raise CaptureError(f"poses needs numpy ({error})") from error
    return skins.run(Capture.open(args.capture), args)


if __name__ == "__main__":
    sys.exit(main())
