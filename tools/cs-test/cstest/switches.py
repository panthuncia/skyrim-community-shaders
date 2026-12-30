"""What a config may name: the game's switches, from its own table (src/Utils/SwitchTable.h), and its features."""

import difflib
import fnmatch
import re

from .paths import REPO_DIR

SWITCH_NAME = re.compile(r'\.name = "(\w+)"')
PREFIXES = re.compile(r"\bkPrefixes\[\] = \{([^}]*)\}")
SHORT_NAME = re.compile(r'\bGetShortName\(\)[^{;]*\{\s*return\s*"([^"]+)"')

# What a config writes instead of a switch that cs-test sets itself.
USE_INSTEAD = {"CS_DISABLE_FEATURES": "[features] <ShortName> = false"}


class ConfigError(Exception):
    """A configuration the harness refuses before launch."""


def switch_text(value):
    """A config value as a switch or the game's INI takes it: 1 and 0 for true and false."""
    return str(int(value) if isinstance(value, bool) else value)


class Switches:
    def __init__(self, names, prefixes=(), features=()):
        self.names = frozenset(names)
        # Families the game reads by a computed name: any name with the prefix is known.
        self.prefixes = tuple(prefixes)
        self.features = sorted(features)

    @classmethod
    def load(cls, repo=REPO_DIR):
        table = (repo / "src" / "Utils" / "SwitchTable.h").read_text(encoding="utf-8")
        features = {name for path in (repo / "src").rglob("*.h") for name in SHORT_NAME.findall(path.read_text(encoding="utf-8", errors="replace"))}
        return cls(SWITCH_NAME.findall(table), re.findall(r'"(\w+)"', PREFIXES.search(table)[1]), features)

    def known(self, name):
        return name in self.names or name.startswith(self.prefixes)

    def env(self, table, where):
        """A config's table of switches as the variables the game gets."""
        for name in table:
            if not self.known(name):
                close = difflib.get_close_matches(name, self.names, n=3, cutoff=0.75)
                raise ConfigError(f"unknown switch {name} in [{where}]: " +
                                  (f"did you mean {', '.join(close)}?" if close else "the game's switches are in src/Utils/SwitchTable.h"))
            if name in USE_INSTEAD:
                raise ConfigError(f"[{where}] {name}: write {USE_INSTEAD[name]} instead")
        return {name: switch_text(value) for name, value in table.items()}

    def expand(self, key):
        """The table and names a --set or --vary key stands for: a switch by its own name, or features.<ShortName>, which may be a pattern."""
        if self.known(key):
            return "env", [key]
        table, _, pattern = key.partition(".")
        found = [name for name in self.features if fnmatch.fnmatchcase(name, pattern)] if table == "features" else []
        if not found:
            raise ConfigError(f"unknown key '{key}': name a switch (CS_DCLF_CULL), a feature (features.Upscaling) or a table's key (run.timeout_s)")
        return "features", found
