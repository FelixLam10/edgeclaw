"""Classify comment blocks: contract/invariant (keep) vs narrative/history (cut).

Used by --classify. It is a triage aid, not an autority: the verdict is printed next to
the block so a human decides, and --apply only acts on blocks marked CUT.
"""

import re

# History: the comment is about what the code used to be. Nothing to do with reading it now.
HISTORY_RE = re.compile(
    r"used to|it once|was once|previously|formerly|no longer|originally|at first|"
    r"before this|after this|this replaced|replaced (the|a|by)|was moved|moved (in|into|to)|"
    r"\bcommit\b|\b[0-9a-f]{7,40}\b (?:fixed|added|removed|did|split|moved)|"
    r"in the (first|initial|old) version|the old |the earlier |had to be|"
    r"we (once|used|tried|had)|an? (earlier|previous) (attempt|version|design|run)|"
    r"history|historically|regression|regressed|broke[n]? (by|a) ",
    re.IGNORECASE,
)

# Narrative: prose explaining a decision at length, without stating a rule the reader must
# obey. Long prose with few code identifiers is the signature.
NARRATIVE_RE = re.compile(
    r"\b(because|so that|which is why|the reason|deliberate|on purpose|worth (noting|stating)|"
    r"the point is|what this buys|what it does not|the whole reason|"
    r"two answers|a different product|the likelier failure|nobody|someone|whoever)\b",
    re.IGNORECASE,
)

# Contract: a rule the reader must obey, or a fact the code cannot express.
CONTRACT_RE = re.compile(
    r"invariant|must (not )?|never |always |guarantee|caller|owns?\b|borrow|"
    r"lifetime|thread|reentrant|not thread-safe|blocking|NUL|nullable|may be NULL|"
    r"returns? (NULL|false|-1)|on failure|undefined unless|precondition|postcondition|"
    r"only valid|invalidat|clamp|overflow|truncat|out of range|1-based|0-based|"
    r"idempotent|atomic|takes ownership|does not take ownership|deep cop|shallow|"
    r"\-1 =|0 = |1 = |@param|@return|TODO|FIXME|XXX|unsafe|do not call",
    re.IGNORECASE,
)


def blocks(text, tokenize, split_lines):
    """Comment blocks as (start_line, end_line, [text lines]), 0-based inclusive."""
    lines = split_lines(text)
    starts = []
    off = 0
    for body, eol in lines:
        starts.append(off)
        off += len(body) + len(eol)

    import bisect

    def line_of(pos):
        return bisect.bisect_right(starts, pos) - 1

    _, comments = tokenize(text)
    out = []
    for start, end, ctext, _ls in comments:
        l0 = line_of(start)
        l1 = line_of(max(start, end - 1))
        out.append((l0, l1, ctext))
    return out, lines


def verdict(ctext, n_lines):
    """(KEEP|CUT|REVIEW, reason)."""
    if re.search(r"clang-format|nolint|fall[- ]?through|FALLTHRU|SPDX|Copyright", ctext, re.I):
        return "KEEP", "directive/licence"
    hist = HISTORY_RE.search(ctext)
    contract = CONTRACT_RE.search(ctext)
    narrative = NARRATIVE_RE.search(ctext)
    if hist and not contract:
        return "CUT", f"history: {hist.group(0)!r}"
    if contract:
        return "KEEP", f"contract: {contract.group(0)!r}"
    if narrative and n_lines > 2:
        return "CUT", f"narrative: {narrative.group(0)!r}"
    if n_lines > 6:
        return "REVIEW", "long block, no contract marker"
    if hist and contract:
        return "REVIEW", "history + contract mixed"
    return "KEEP", "short"
