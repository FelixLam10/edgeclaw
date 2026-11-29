"""Apply exact text substitutions to files, CRLF-safe.

    python3 tools/apply_edits.py edits.json

edits.json: [{"path": "src/x.c", "old": "...", "new": "..."}, ...]

Matching is done on newline-normalized text (LF), and the file's own line ending is
restored on write, so a CRLF checkout is not rewritten into a whole-file diff. Every
substitution must match exactly once unless "count" says otherwise; a miss aborts before
anything is written.
"""

import json
import sys


def read(path):
    with open(path, encoding="utf-8", newline="") as fh:
        return fh.read()


def detect_eol(text):
    return "\r\n" if "\r\n" in text else "\n"


def main(spec_path):
    with open(spec_path, encoding="utf-8") as fh:
        edits = json.load(fh)

    by_file = {}
    for e in edits:
        by_file.setdefault(e["path"], []).append(e)

    planned = {}
    errors = []
    for path, items in by_file.items():
        raw = read(path)
        eol = detect_eol(raw)
        text = raw.replace("\r\n", "\n")
        for e in items:
            old = e["old"].replace("\r\n", "\n")
            new = e["new"].replace("\r\n", "\n")
            n = text.count(old)
            want = e.get("count", 1)
            if n != want:
                errors.append(f"{path}: expected {want} match(es), found {n}: {old[:70]!r}")
                continue
            text = text.replace(old, new)
        planned[path] = (text, eol)

    if errors:
        print("aborted, nothing written:")
        for err in errors:
            print("  " + err)
        return 1

    for path, (text, eol) in planned.items():
        with open(path, "w", encoding="utf-8", newline="") as fh:
            fh.write(text.replace("\n", eol) if eol != "\n" else text)
        print(f"edited {path}")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1]))
