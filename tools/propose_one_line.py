"""Propose a one-line replacement for each comment block in a file (policy C triage).

    python3 tools/propose_one_line.py src/app/edc_app.c

Prints a review table: old block -> proposed single line (or DELETE). Nothing is written.
The proposal is a starting point: a human edits the file. A block that names no rule is
dropped, which is the point of the policy.
"""

import re
import sys

sys.path.insert(0, "tools")
import comment_policy as cp
import trim_comments as tc

BANNER_RE = re.compile(r"[─═━│╭╮╰╯]{2,}")
KEEP_RE = cp.CONTRACT_RE


def clean(text):
    """Strip comment delimiters and decoration from a block."""
    t = text
    t = re.sub(r"^\s*/\*+", " ", t)
    t = re.sub(r"\*/\s*$", " ", t)
    t = re.sub(r"^\s*\*+", " ", t, flags=re.M)
    t = re.sub(r"^\s*//+", " ", t, flags=re.M)
    t = BANNER_RE.sub(" ", t)
    t = t.replace("──", " ").replace("`", "")
    return re.sub(r"\s+", " ", t).strip()


def sentences(text):
    # Split on ". " but keep abbreviations such as "e.g." intact often enough for triage.
    parts = re.split(r"(?<=[.!?])\s+", text)
    return [p.strip() for p in parts if p.strip()]


def propose(ctext, n_lines):
    body = clean(ctext)
    if not body:
        return "DELETE", "banner only"
    v, why = cp.verdict(ctext, n_lines)
    if v == "KEEP" and "directive" in why:
        return "KEEP AS IS", why
    for s in sentences(body):
        if KEEP_RE.search(s) and len(s) <= 110:
            return s, why
    if n_lines == 1 and len(body) <= 110 and re.search(r"\b(is|are|the|a)\b", body):
        return body, "already one line"
    return "DELETE", why


def main(paths):
    for path in paths:
        with open(path, encoding="utf-8", newline="") as fh:
            text = fh.read()
        blks, _ = cp.blocks(text, tc.tokenize, tc.split_lines)
        print(f"===== {path}: {len(blks)} blocks =====")
        for l0, l1, ctext in blks:
            prop, why = propose(ctext, l1 - l0 + 1)
            span = f"{l0 + 1}-{l1 + 1}" if l1 > l0 else f"{l0 + 1}"
            print(f"[{span}] ({why})")
            print(f"   -> {prop}")


if __name__ == "__main__":
    main(sys.argv[1:])
