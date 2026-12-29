"""The C++ text helpers the source checkers share."""

import re

WORD_BEFORE = re.compile(r"(?<![\w'])\d[\w.']*\Z")


def strip_code(text):
    """The text with comments and string and character literals blanked (newlines kept, so offsets and lines still match)."""
    out = list(text)
    i, n = 0, len(text)
    while i < n:
        c = text[i]
        if c == "/" and i + 1 < n and text[i + 1] == "/":
            while i < n and text[i] != "\n":
                out[i] = " "
                i += 1
        elif c == "/" and i + 1 < n and text[i + 1] == "*":
            end = text.find("*/", i + 2)
            end = n if end < 0 else end + 2
            for j in range(i, end):
                if text[j] != "\n":
                    out[j] = " "
            i = end
        elif c == "R" and text.startswith('R"', i) and (i == 0 or not (text[i - 1].isalnum() or text[i - 1] == "_")):
            open_paren = text.find("(", i + 2)
            delimiter = text[i + 2 : open_paren]
            end = text.find(")" + delimiter + '"', open_paren)
            end = n if end < 0 else end + len(delimiter) + 2
            for j in range(i, end):
                if text[j] != "\n":
                    out[j] = " "
            i = end
        elif c in "\"'":
            # A digit separator (1'000) is in a word that starts with a digit; a literal's prefix (L'a') does not.
            if c == "'" and WORD_BEFORE.search(text, max(0, i - 80), i):
                i += 1
                continue
            j = i + 1
            while j < n and text[j] != c and text[j] != "\n":
                j += 2 if text[j] == "\\" else 1
            j = j + 1 if j < n and text[j] == c else min(j, n)  # an unclosed one ends before the newline
            for k in range(i, j):
                out[k] = " "
            i = j
        else:
            i += 1
    return "".join(out)
