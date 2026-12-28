#!/usr/bin/env python3
"""Compare the constants that C++ and the shaders both write down: offsets, flags, sizes and limits of what one side makes and the other reads.

A compiler sees only its own side, so a number changed on one of them builds and draws wrong. This check reads both. A shader constant is
compared when either

- the comment on its line, or the one that ends on the line above, says what it mirrors:
    static const uint Segments = 64;       // Mirrors RealRain::kLayerSegments
    static const uint kLatchCullEye = 368; // Mirrors offsetof(BuildDrawsLatch, cullEye)
  Also sizeof(T), an enumerator with its scope, and a sum or product of them. A size or an offset is what a static_assert in src/ says
  it is, with == and a number, so the C++ compiler has checked it. What the comment names must exist and have a value; or
- a C++ constant has the same name, and the name starts with k and a capital. C++'s kNameWord is the same as the shader's kName, which counts
  bytes, and so is its kNameOffset. If the shader's comments name a C++ file that has the
  constant ("Must match GrassLayout.h"), that file's is meant. Otherwise every C++ constant of that name has to agree.

LOCAL lists the names that only happen to be the same. A pair of one name that the script can't evaluate is listed with --verbose, and is
an error where a comment asks for the comparison.

Exit code 0 when every pair agrees.

Usage:
  python tools/check-shader-constants.py [--verbose]
"""

import argparse
import ast
import re
import struct
import sys
from bisect import bisect_right
from collections import defaultdict
from pathlib import Path
from typing import NamedTuple

from cpp_code import strip_code

ROOT = Path(__file__).resolve().parents[1]

# A shader file's names for values of its own, which C++ uses for something else.
LOCAL = {
    "ContentsReduce.cs.hlsl": ("kGroup",),
    "FrameValuesScatterCS.hlsl": ("kThreads",),
    "GrassCullCS.hlsl": ("kPi",),
    "GrassIndicesCS.hlsl": ("kThreads",),
    "PixelRowsCS.hlsl": ("kThreads",),
    "RayAgreementCS.hlsl": ("kSamples",),
}

HLSL_CONSTANT = re.compile(r"\bstatic\s+const\s+(?:uint|int|float|half|bool|min16float|min16uint|uint16_t|float16_t)\s+(\w+\s*=[^;{]*);")
HLSL_DEFINE = re.compile(r"^[ \t]*#[ \t]*define[ \t]+(\w+)[ \t]+([^\n]+)$", re.M)
HLSL_DEFAULT = re.compile(r"^[ \t]*#[ \t]*ifndef[ \t]+(\w+)", re.M)
CPP_CONSTANT = re.compile(r"\bconstexpr\s+(?:static\s+|inline\s+)*(?:const\s+)?[\w:]+(?:\s*<[^<>;=]*>)?\s+(\w+\s*(?:=|\{)[^;]*);|\bstatic\s+const\s+(?:std::)?\w+\s+(\w+\s*=[^;]*);")
CPP_SCOPE = re.compile(r"\bnamespace\s+([\w:]+)\s*$|\b(?:struct|class|union)\s+(?:\w+\([^()]*\)\s+)?(\w+)[^;(){}=]*$|\benum\s+(?:class\s+|struct\s+)?(\w*)[^;(){}=]*$")
CPP_NAME = r"(?:(?:\w+::)+\w+|k[A-Z]\w*|[A-Z][A-Z0-9]*_[A-Z0-9_]+)\b(?!\()"
CPP_TERM = rf"(?:(?:sizeof|offsetof)\([\w:, ]+\)|{CPP_NAME})"
MIRRORS = re.compile(rf"\bMirrors\s+({CPP_TERM}(?:\s*[-+*/]\s*(?:\d+\b|{CPP_TERM}))*)")
STATIC_ASSERT = re.compile(r"\bstatic_assert\s*\(")
LAYOUT_FACT = re.compile(r"\s*\(*\s*(sizeof|offsetof)\s*\(\s*([\w:]+)\s*(?:,\s*([\w.\[\]]+)\s*)?\)\s*==\s*([^=]+?)\s*\Z", re.S)
CPP_FILE = re.compile(r"\b(\w+\.(?:h|cpp))\b")
SHARED_NAME = re.compile(r"k[A-Z]\w*\Z")


BUILTIN_SIZES = {"uint8_t": 1, "int8_t": 1, "uint16_t": 2, "int16_t": 2, "uint32_t": 4, "int32_t": 4, "float": 4, "uint64_t": 8, "int64_t": 8,
                 "double": 8, "float2": 8, "float3": 12, "float4": 16, "float4x4": 64}


class Constant(NamedTuple):
    name: str  # with its scopes in C++
    text: str
    path: Path
    line: int


def split_top(text, separator=","):
    """text at the separators outside brackets."""
    parts, depth, start = [], 0, 0
    for i, c in enumerate(text):
        depth += (c in "([{") - (c in ")]}")
        if c == separator and depth == 0:
            parts.append(text[start:i])
            start = i + 1
    return [*parts, text[start:]]


def declarators(text):
    """(name, expression) of each `name = value` or `name{ value }` in a declaration."""
    for part in split_top(text):
        if match := re.match(r"\s*(\w+)\s*(?:=\s*(.+)|\{(.*)\})\s*\Z", part, re.S):
            yield match[1], (match[2] or match[3] or "0").strip()


def line_of(text, at):
    return text.count("\n", 0, at) + 1


def read_cpp(path):
    """A C++ file's constants, and the sizes and offsets its static_asserts state: ((sizeof or offsetof, field, scoped type), number)."""
    code = strip_code(path.read_text(encoding="utf-8", errors="replace"))
    code = re.sub(r"^[ \t]*#[^\n]*(?:\\\n[^\n]*)*", lambda match: re.sub(r"[^\n]", " ", match[0]), code, flags=re.M)
    constants, facts = [], []
    # Each position's scopes, from the text in front of every opening brace.
    scopes, changes, start = [], [(0, "")], 0
    for match in re.finditer(r"[{};]", code):
        at, c = match.start(), match[0]
        if c == "{":
            head = CPP_SCOPE.search(code, start, at)
            name = next((group for group in head.groups() if group), "") if head else ""
            if head and head[3] is not None:
                constants += enumerators(code, at, "::".join([*filter(None, scopes), *filter(None, [name])]), path)
            scopes.append(name)
        elif c == "}" and scopes:
            scopes.pop()
        if c != ";":
            changes.append((at, "::".join(filter(None, scopes))))
        start = at + 1
    positions = [at for at, _ in changes]

    def scope_at(at):
        return changes[bisect_right(positions, at) - 1][1]

    for match in CPP_CONSTANT.finditer(code):
        scope = scope_at(match.start())
        for name, text in declarators(match[1] or match[2]):
            constants.append(Constant(f"{scope}::{name}" if scope else name, text, path, line_of(code, match.start())))

    for match in STATIC_ASSERT.finditer(code):
        depth, end = 1, match.end()
        while depth and end < len(code):
            depth += (code[end] == "(") - (code[end] == ")")
            end += 1
        condition = split_top(code[match.end() : end - 1])[0]
        if "||" in condition:
            continue
        for part in condition.split("&&"):
            if fact := LAYOUT_FACT.match(part):
                scope = scope_at(match.start())
                owner = f"{scope}::{fact[2]}" if scope else fact[2]
                facts.append(((fact[1], fact[3], owner), Constant(f"{scope}::{fact[1]}", fact[4], path, line_of(code, match.start()))))
    return constants, facts


def enumerators(code, brace, scope, path):
    end = code.find("}", brace)
    previous = None
    for part in split_top(code[brace + 1 : end]):
        match = re.match(r"\s*(\w+)\s*(?:=\s*(.+))?\s*\Z", part, re.S)
        if not match:
            continue
        name, text = f"{scope}::{match[1]}" if scope else match[1], match[2]
        text = text or (f"({previous}) + 1" if previous else "0")
        yield Constant(name, text, path, line_of(code, brace))
        previous = match[1]


def hlsl_constants(path):
    source = path.read_text(encoding="utf-8", errors="replace")
    code = strip_code(source)
    lines = source.splitlines()

    def marker(line):
        """The C++ name that the comment at a constant's line, or right above it, gives."""
        own = lines[line - 1].partition("//")[2]
        above = lines[line - 2].strip() if line > 1 else ""
        match = MIRRORS.search(own) or (MIRRORS.search(above) if above.startswith(("//", "*", "/*")) else None)
        return match[1] if match else None

    defaults = set(HLSL_DEFAULT.findall(code))
    for match in HLSL_CONSTANT.finditer(code):
        for name, text in declarators(match[1]):
            line = line_of(code, match.start())
            yield Constant(name, text, path, line), marker(line)
    for match in HLSL_DEFINE.finditer(code):
        line = line_of(code, match.start())
        # A default that C++ overrides with a define is no copy.
        yield Constant(match[1], match[2].strip(), path, line), None if match[1] in defaults else marker(line)


class Unknown(Exception):
    pass


FUNCTIONS = {
    "std__popcount": lambda v: bin(v).count("1"), "std__bit_width": lambda v: v.bit_length(), "std__to_underlying": lambda v: v,
    "std__max": max, "std__min": min, "max": max, "min": min,
}
CASTS = r"(?:std::)?u?int(?:8|16|32|64)?_t|(?:std::)?size_t|uint|int|float|double|unsigned|bool"


class Evaluator:
    def __init__(self, resolve, layout=None):
        self.resolve = resolve
        self.layout = layout or {}
        self.values = {}

    def value(self, constant):
        """The constant's value. Unknown when it is not a number this script can work out."""
        if constant not in self.values:
            self.values[constant] = None  # a constant that needs itself has no value
            try:
                self.values[constant] = self.evaluate(constant)
            except (Unknown, SyntaxError, ValueError, TypeError, ZeroDivisionError, OverflowError):
                pass
        if self.values[constant] is None:
            raise Unknown
        return self.values[constant]

    def evaluate(self, constant):
        text = re.sub(r"(?<=[0-9a-fA-F])'(?=[0-9a-fA-F])", "", constant.text)
        text = re.sub(r"\b(0[xX][0-9a-fA-F]+|\d+)[uUlLzZ]+\b", r"\1", text)
        text = re.sub(r"(\d\.\d*|\.\d+|\b\d+[eE][-+]?\d+)[fFhH]\b", r"\1", text)
        text = re.sub(r"\bstatic_cast\s*<[^<>]*>", "", text)
        text = re.sub(r"\b(sizeof|offsetof)\s*\(\s*([\w:]+)\s*(?:,\s*([\w.\[\]]+)\s*)?\)", lambda match: str(self.layout_value(*match.groups())), text)
        text = re.sub(rf"\b(?:{CASTS})\s*(?=\()", "", text)
        text = re.sub(rf"\(\s*(?:{CASTS})\s*\)", "", text)
        text = re.sub(rf"\b(?:{CASTS})\s*\{{([^{{}}]*)\}}", r"(\1)", text)
        text = text.replace("::", "__").replace("&&", " and ").replace("||", " or ").replace("\n", " ").strip()
        if "?" in text:
            raise Unknown
        return self.node(ast.parse(text, mode="eval").body, constant)

    def layout_value(self, kind, type_name, field):
        short = type_name.rsplit("::", 1)[-1]
        if kind == "sizeof" and short in BUILTIN_SIZES:
            return BUILTIN_SIZES[short]
        # A name that two structs share needs as much of its scope as tells them apart.
        numbers = [number for owner, number in self.layout.get((kind, field), []) if f"::{owner}".endswith(f"::{type_name}")]
        return self.value(only_value(self, numbers))

    def node(self, node, constant):
        if isinstance(node, ast.Constant) and isinstance(node.value, (int, float)):
            return node.value
        if isinstance(node, ast.Name):
            if node.id in ("true", "false"):
                return int(node.id == "true")
            return self.value(self.resolve(node.id.replace("__", "::"), constant))
        if isinstance(node, ast.UnaryOp):
            value = self.node(node.operand, constant)
            return {ast.USub: lambda: -value, ast.UAdd: lambda: value, ast.Invert: lambda: ~value & 0xFFFFFFFF, ast.Not: lambda: int(not value)}[type(node.op)]()
        if isinstance(node, ast.BinOp):
            a, b = self.node(node.left, constant), self.node(node.right, constant)
            whole = isinstance(a, int) and isinstance(b, int)
            operators = {
                ast.Add: lambda: a + b, ast.Sub: lambda: a - b, ast.Mult: lambda: a * b, ast.Div: lambda: a // b if whole else a / b, ast.Mod: lambda: a % b,
                ast.LShift: lambda: a << b, ast.RShift: lambda: a >> b, ast.BitOr: lambda: a | b, ast.BitAnd: lambda: a & b, ast.BitXor: lambda: a ^ b,
            }
            if type(node.op) in operators:
                return operators[type(node.op)]()
        if isinstance(node, ast.Call) and isinstance(node.func, ast.Name) and node.func.id in FUNCTIONS and not node.keywords:
            return FUNCTIONS[node.func.id](*[self.node(argument, constant) for argument in node.args])
        raise Unknown


def same(a, b):
    if isinstance(a, float) or isinstance(b, float):
        return struct.pack("f", a) == struct.pack("f", b)
    return a & 0xFFFFFFFF == b & 0xFFFFFFFF


def only_value(evaluator, constants):
    """The one value the constants share. Unknown when one has none, or they differ."""
    values = [evaluator.value(constant) for constant in constants]
    if not values or any(not same(value, values[0]) for value in values):
        raise Unknown
    return constants[0]


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--verbose", action="store_true", help="list the pairs, and the constants without a value")
    args = parser.parse_args()

    cpp_by_name, layout = defaultdict(list), defaultdict(list)
    for path in sorted((ROOT / "src").rglob("*")):
        if path.suffix in (".h", ".cpp", ".inl", ".hpp"):
            constants, facts = read_cpp(path)
            for constant in constants:
                cpp_by_name[constant.name.rsplit("::", 1)[-1]].append(constant)
            for (kind, field, owner), number in facts:
                layout[(kind, field)].append((owner, number))

    def named(name):
        """The C++ constants a name with some of its scopes means."""
        return [constant for constant in cpp_by_name[name.rsplit("::", 1)[-1]] if f"::{constant.name}".endswith(f"::{name}")]

    def resolve_cpp(name, user):
        scopes = user.name.split("::")[:-1]
        while True:
            full = "::".join([*scopes, name])
            if found := [constant for constant in cpp_by_name[name.rsplit("::", 1)[-1]] if constant.name == full and constant != user]:
                return next((constant for constant in found if constant.path == user.path), found[0])
            if not scopes:
                return only_value(cpp_values, [constant for constant in named(name) if constant != user])
            scopes.pop()

    hlsl, hlsl_by_name, cpp_files = [], defaultdict(list), {}
    roots = [ROOT / "package/Shaders", *sorted((ROOT / "features").glob("*/Shaders"))]
    for path in sorted(path for root in roots for path in root.rglob("*") if path.suffix in (".hlsl", ".hlsli")):
        cpp_files[path] = set(CPP_FILE.findall(path.read_text(encoding="utf-8", errors="replace")))
        for constant, mirrors in hlsl_constants(path):
            hlsl.append((constant, mirrors))
            hlsl_by_name[constant.name].append(constant)

    def resolve_hlsl(name, user):
        found = [constant for constant in hlsl_by_name[name.rsplit("::", 1)[-1]] if constant != user]
        return only_value(hlsl_values, [constant for constant in found if constant.path == user.path] or found)

    cpp_values, hlsl_values = Evaluator(resolve_cpp, layout), Evaluator(resolve_hlsl)

    def where(constant):
        return f"{constant.path.relative_to(ROOT).as_posix()}:{constant.line}"

    def same_name(name):
        """The C++ constants of a shader constant's name. A counter word's offset is four bytes for each word in front of it."""
        words = [word._replace(text=f"{word.name} * 4") for word in cpp_by_name.get(f"{name}Word", [])]
        return cpp_by_name.get(name) or cpp_by_name.get(f"{name}Offset") or words

    def partners_of(constant, mirrors):
        """The C++ constants a shader constant has to agree with."""
        if mirrors and not re.fullmatch(r"[\w:]+", mirrors):
            return [Constant(mirrors, mirrors, constant.path, constant.line)]  # an expression, which the C++ side's evaluator works out
        found = named(mirrors) if mirrors else same_name(constant.name)
        return [partner for partner in found if partner.path.name in cpp_files[constant.path]] or found

    errors, pairs, unknown, used_local = [], 0, [], set()
    for constant, mirrors in hlsl:
        if not mirrors and (not SHARED_NAME.match(constant.name) or not same_name(constant.name)):
            continue
        if not mirrors and constant.name in LOCAL.get(constant.path.name, ()):
            used_local.add((constant.path.name, constant.name))
            continue
        partners = partners_of(constant, mirrors)
        label = f"{where(constant)}: {constant.name}"
        if not partners:
            errors.append(f"{label} mirrors {mirrors}, which is no constant in src/")
            continue
        try:
            value = hlsl_values.value(constant)
            theirs = [(partner, cpp_values.value(partner)) for partner in partners]
        except Unknown:
            side = mirrors if partners[0].path == constant.path else where(partners[0])
            (errors if mirrors else unknown).append(f"{label} or its C++ side ({side}) has no value this script can work out")
            continue
        different = [f"{partner.name} = {other} ({where(partner)})" for partner, other in theirs if not same(value, other)]
        if different and len(different) < len(theirs):
            errors.append(f"{label} = {value}: C++ has several of this name with other values, so write which one it mirrors: {'; '.join(different)}")
        elif different:
            errors.append(f"{label} = {value}, but {'; '.join(different)}")
        else:
            pairs += 1
            if args.verbose:
                print(f"{label} = {value}: {', '.join(partner.name for partner in partners)}")
    for file, name in sorted({(file, name) for file, names in LOCAL.items() for name in names} - used_local):
        errors.append(f"LOCAL has {file}'s {name}, which is no longer a name on both sides")

    if args.verbose:
        for line in unknown:
            print(f"no value: {line}")
    for error in errors:
        print(error)
    print(f"{pairs} shader constants compared with C++, {len(errors)} errors, {len(unknown)} without a value")
    return 1 if errors else 0


if __name__ == "__main__":
    sys.exit(main())
