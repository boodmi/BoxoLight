#!/usr/bin/env python3
"""Keeps the language files in app/languages in step with the code.

The texts of BoxoLight are written in English in the code: qsTr("...") in
QML, tr("...") and Tr("...") in C++. Every other language is a JSON file:

    { "language": "Русский", "strings": { "Connect": "Подключиться" } }

This script reads the code and, in every language file, adds the texts that
are new (with an empty translation: the program shows English for those),
drops the ones that are gone and puts all of them in the order of the code.

    scripts/update-languages.py            update all files
    scripts/update-languages.py --check    change nothing, fail if a file is out of step
    scripts/update-languages.py --new de Deutsch
                                           start app/languages/de.json
"""

import json
import os
import re
import sys

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "app")
LANGUAGES = os.path.join(ROOT, "languages")
SKIP_FOLDERS = ("SDL_GameControllerDB", "deploy", "res", "languages", "shaders")
EXTENSIONS = (".qml", ".cpp", ".h", ".mm")

# name of the function -> which argument is the text
FUNCTIONS = {"qsTr": 0, "tr": 0, "Tr": 0, "QT_TR_NOOP": 0, "translate": 1, "qsTranslate": 1, "QT_TRANSLATE_NOOP": 1}

CALL = re.compile(r"(?<![A-Za-z0-9_])(" + "|".join(FUNCTIONS) + r")\s*\(")
ESCAPES = {"n": "\n", "t": "\t", "r": "\r", '"': '"', "'": "'", "\\": "\\", "0": "\0"}


def blank_comments(source):
    """The same text with comments replaced by spaces; strings are left alone."""
    out = []
    i = 0
    n = len(source)
    while i < n:
        c = source[i]
        if c in "\"'":
            j = i + 1
            while j < n and source[j] != c and source[j] != "\n":
                j += 2 if source[j] == "\\" else 1
            out.append(source[i:j + 1])
            i = j + 1
        elif source.startswith("//", i):
            j = source.find("\n", i)
            j = n if j < 0 else j
            out.append(" " * (j - i))
            i = j
        elif source.startswith("/*", i):
            j = source.find("*/", i)
            j = n if j < 0 else j + 2
            out.append(re.sub(r"[^\n]", " ", source[i:j]))
            i = j
        else:
            out.append(c)
            i += 1
    return "".join(out)


def read_literal(source, i):
    """A text made of one or more "..." pieces glued by spaces or +.
    Returns (text, position after it) or (None, i)."""
    parts = []
    n = len(source)
    while True:
        while i < n and source[i] in " \t\r\n":
            i += 1
        if i >= n or source[i] != '"':
            break
        i += 1
        piece = []
        while i < n and source[i] != '"':
            if source[i] == "\\":
                i += 1
                if source[i] == "u":
                    piece.append(chr(int(source[i + 1:i + 5], 16)))
                    i += 5
                    continue
                if source[i] == "x":
                    digits = re.match(r"[0-9A-Fa-f]+", source[i + 1:]).group(0)
                    piece.append(chr(int(digits, 16)))
                    i += 1 + len(digits)
                    continue
                piece.append(ESCAPES.get(source[i], source[i]))
            else:
                piece.append(source[i])
            i += 1
        i += 1
        parts.append("".join(piece))

        j = i
        while j < n and source[j] in " \t\r\n":
            j += 1
        if j < n and source[j] == '"':
            # "a" "b" in C++
            i = j
            continue
        if j < n and source[j] == "+":
            # "a" + "b" is one text, "a" + name is not ours to read
            k = j + 1
            while k < n and source[k] in " \t\r\n":
                k += 1
            if k < n and source[k] == '"':
                i = k
                continue
        break
    if not parts:
        return None, i
    return "".join(parts), i


def texts_of(source):
    source = blank_comments(source)
    for match in CALL.finditer(source):
        i = match.end()
        index = FUNCTIONS[match.group(1)]
        text = None
        for argument in range(index + 2):
            value, i = read_literal(source, i)
            if value is None:
                break
            if argument == index:
                text = value
            elif argument == index + 1:
                # A note that tells two uses of the same English text apart
                text = text + "|" + value
            while i < len(source) and source[i] in " \t\r\n":
                i += 1
            if i < len(source) and source[i] == ",":
                i += 1
            else:
                break
        if text:
            yield text


def collect():
    found = {}
    for folder, folders, files in os.walk(ROOT):
        folders[:] = sorted(f for f in folders if f not in SKIP_FOLDERS)
        for name in sorted(files):
            if not name.endswith(EXTENSIONS):
                continue
            path = os.path.join(folder, name)
            with open(path, encoding="utf-8") as file:
                for text in texts_of(file.read()):
                    found.setdefault(text, os.path.relpath(path, ROOT))
    return found


def placeholders(text):
    return sorted(set(re.findall(r"%\d+", text)))


def main():
    arguments = sys.argv[1:]
    check = "--check" in arguments
    found = collect()

    if "--new" in arguments:
        at = arguments.index("--new")
        code, name = arguments[at + 1], arguments[at + 2]
        path = os.path.join(LANGUAGES, code + ".json")
        if os.path.exists(path):
            sys.exit(path + " is already there")
        with open(path, "w", encoding="utf-8") as file:
            json.dump({"language": name, "strings": {}}, file)

    problems = 0
    for name in sorted(os.listdir(LANGUAGES)):
        if not name.endswith(".json"):
            continue
        path = os.path.join(LANGUAGES, name)
        with open(path, encoding="utf-8") as file:
            before = file.read()
        data = json.loads(before)
        old = data.get("strings", {})

        strings = {text: old.get(text, "") for text in found}
        gone = [text for text in old if text not in found]
        empty = [text for text in strings if not strings[text]]
        broken = [text for text in strings
                  if strings[text] and placeholders(strings[text]) != placeholders(text)]

        after = json.dumps({"language": data.get("language", name[:-5]), "strings": strings},
                           ensure_ascii=False, indent=4) + "\n"

        print("%s: %d texts, %d not translated, %d dropped" % (name, len(strings), len(empty), len(gone)))
        for text in empty:
            print("  not translated (%s): %r" % (found[text], text))
        for text in gone:
            print("  dropped: %r = %r" % (text, old[text]))
        for text in broken:
            print("  %%1, %%2... differ from the English text: %r" % text)
            problems += 1

        if after != before:
            if check:
                print("  out of step with the code: run scripts/update-languages.py")
                problems += 1
            else:
                with open(path, "w", encoding="utf-8") as file:
                    file.write(after)

    sys.exit(1 if problems else 0)


if __name__ == "__main__":
    main()
