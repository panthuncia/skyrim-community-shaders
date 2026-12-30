"""mesh/ of a capture: the meshes drawn in one frame, their checks and their history. mesh/README.txt describes the files."""

import csv
import io

from contents import drawn_at, need_mesh
from frame import CaptureError


def table(capture, name, delimiter="\t"):
    text = capture.bytes("mesh/" + name).decode("utf-8", "replace")
    return list(csv.DictReader(io.StringIO(text), delimiter=delimiter, quoting=csv.QUOTE_NONE))


def section(capture, name, title, number):
    """The lines of history.txt or shapes.txt below the title line of this number, with that line."""
    lines, inside = [], False
    if f"mesh/{name}" in capture:
        for line in capture.bytes(f"mesh/{name}").decode("utf-8", "replace").splitlines():
            if line.startswith(title + " "):
                inside = line.split()[1] == number
            if inside:
                lines.append(line)
    return lines


def shape_lines(capture, number):
    """What the scene learned of an object's shape."""
    lines = section(capture, "shapes.txt", "object", number)
    if not lines:
        return []
    return ["its shape's history" + (" (drawn with another mesh than the shape has)" if lines[0].endswith(" STALE") else ""), *lines[1:]]


def object_lines(capture, row):
    lines = [f"object {row['object']}: {row['name < parents']}",
             f"  owner {row['owner']}, object LOD {'yes' if row['object LOD'] == '1' else 'no'}",
             f"  bound {row['bound x']} {row['bound y']} {row['bound z']}, radius {row['bound radius']}",
             f"  world {row['world (3 rows)']}",
             f"  draws index ranges {row['drawn index ranges']}"]
    if own := row.get("the shape's mesh"):
        lines.append(f"  the shape's own mesh against the drawn one: {own}")
    return lines + shape_lines(capture, row["object"])


def mesh_lines(capture, row):
    lines = [f"mesh {row['mesh']}: {row['result']}" + (f", step: {row['step']}" if row["result"] == "FAILED" else "")]
    lines += [f"  {check:17} {row[check]}" for check in ("vertices", "indices", "index pool", "draw", "indices in range")]
    lines.append(f"  farthest corner {row['farthest corner (radii)']} and longest edge {row['longest edge (radii)']} of the bound's radius"
                 + (" (leaves its bound)" if row["leaves its bound"] == "1" else ""))
    vertices, indices = row["engine's vertices"], row["engine's indices"]
    lines.append(f"  against the engine's own copy: vertices {vertices}, indices {indices}")
    if row["detail"]:
        lines.append(f"  {row['detail']}")
    return lines + (section(capture, "history.txt", "mesh", row["mesh"]) or ["no history"])


def head(capture):
    frame = need_mesh(capture)
    return [f"frame {frame['renderFrame']}, picture of it: {frame['screenshot']['file']}"]


def suspects(capture):
    """The failed meshes, those that leave their bound, and the objects drawn with another mesh than their shape has."""
    lines = head(capture)
    meshes = table(capture, "meshes.tsv")
    objects = {row["object"]: row for row in table(capture, "objects.tsv")}
    for title, test in (("failed", lambda m: m["result"] == "FAILED"),
                        ("leave their bound", lambda m: m["leaves its bound"] == "1" and m["result"] != "FAILED")):
        found = [m for m in meshes if test(m)]
        lines.append(f"{len(found)} of {len(meshes)} meshes {title}")
        for mesh in found[:30]:
            owner = objects.get(mesh["objects"].split(",")[0], {})
            lines.append(f"  mesh {mesh['mesh']}, {mesh['pixels']} pixels, {mesh['step']}: {owner.get('name < parents', '?')} ({owner.get('owner', '?')})"
                         f" farthest {mesh['farthest corner (radii)']} radii {mesh['detail']}")
    if "mesh/stale.tsv" in capture:
        stale = table(capture, "stale.tsv")
        lines.append(f"{len(stale)} of {need_mesh(capture)['check']['objectsCompared']} objects are drawn with another mesh than their shape has")
        for row in stale[:30]:
            own = row["the shape's mesh"]
            lines += [f"  object {row['object']} at {row['x']} {row['y']} {row['z']}: {row['name < parents']}", f"    {own}",
                      *([f"    its range in the index pool: {pool}"] if (pool := row.get("index pool", "same")) != "same" else []), *shape_lines(capture, row["object"])]
    return lines


def by_number(capture, number):
    """A mesh by its number in meshes.tsv, with its objects."""
    lines = head(capture)
    mesh = next((row for row in table(capture, "meshes.tsv") if row["mesh"] == number), None)
    if not mesh:
        raise CaptureError(f"mesh {number} was not drawn")
    owners = mesh["objects"].split(",")
    for row in table(capture, "objects.tsv"):
        if row["object"] in owners:
            lines += object_lines(capture, row)
    return lines + mesh_lines(capture, mesh)


def at_pixel(capture, x, y):
    """The object drawn at a pixel of mesh/screenshot.png."""
    found = drawn_at(capture, x, y)
    lines = head(capture)
    if found.draw is None:
        return [*lines, f"({x}, {y}) has no draw of the Z-prepass: the sky, or something the picture leaves out (mesh/README.txt)"]
    lines.append(f"({x}, {y}), drawn as ({found.x}, {found.y}): draw {found.draw} of phase {found.row.get('phase')}, triangle {found.triangle}, "
                 f"depth {found.depth:.6f}, {found.row.get('pixels')} pixels in all")
    lines += object_lines(capture, found.object) if found.object else [f"object {found.row.get('object')} is not in the tables: the draw itself is wrong"]
    return lines + (mesh_lines(capture, found.mesh) if found.mesh else [])
