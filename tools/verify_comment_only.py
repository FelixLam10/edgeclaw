"""Prove a comment-only edit: the code tokens of HEAD:path equal those of the worktree file.

    python3 tools/verify_comment_only.py src/app/edc_app.h [more paths...]

Exit 0 when every file's token stream is unchanged; prints the first divergence otherwise.
"""

import subprocess
import sys

sys.path.insert(0, "tools")
import trim_comments as tc


def tokens_of(text):
    toks, _ = tc.tokenize(text)
    return toks


def main(paths):
    bad = 0
    for path in paths:
        head = subprocess.run(
            ["git", "show", f"HEAD:{path.replace(chr(92), '/')}"],
            capture_output=True,
        )
        if head.returncode != 0:
            print(f"{path}: not in HEAD, skipped")
            continue
        old = tokens_of(head.stdout.decode("utf-8"))
        with open(path, encoding="utf-8", newline="") as fh:
            new = tokens_of(fh.read())
        if old == new:
            print(f"{path}: code identical ({len(new)} tokens), comments only")
            continue
        bad += 1
        for i, (a, b) in enumerate(zip(old, new)):
            if a != b:
                print(f"{path}: DIVERGES at token {i}: {a} -> {b}")
                print("  before:", old[max(0, i - 5): i + 3])
                print("  after: ", new[max(0, i - 5): i + 3])
                break
        else:
            print(f"{path}: DIVERGES in length {len(old)} -> {len(new)}")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
