#!/usr/bin/env python3
"""Keep README.md (Chinese) and README.en.md (English) in step (make host-test).

The two are translations of each other, so their words differ; what must not
differ is their shape and their facts:
  - the same sections (## headings), in the same order and number;
  - in each section, the same number of table rows and code blocks;
  - in each code block, the same lines, each starting with the same two words
    once comments (# …) are removed: a command changed in one is changed in both,
    while comments and placeholders may be translated;
  - the same link targets, apart from the two pointing at each other.
Prints each difference and exits 1 when there is any.
"""
from __future__ import annotations

import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
PAIR = (ROOT / "README.md", ROOT / "README.en.md")
EACH_OTHER = {"README.md", "README.en.md"}


def sections(text: str) -> list[dict]:
    out = [{"title": "(top)", "rows": 0, "blocks": []}]
    block = None
    for line in text.splitlines():
        if block is not None:
            if line.startswith("```"):
                out[-1]["blocks"].append(block)
                block = None
            else:
                block.append(line)
            continue
        if line.startswith("```"):
            block = []
        elif line.startswith("## "):
            out.append({"title": line[3:].strip(), "rows": 0, "blocks": []})
        elif line.lstrip().startswith("|"):
            out[-1]["rows"] += 1
    return out


def command_words(line: str) -> list[str]:
    return line.split("#", 1)[0].split()[:2]


def links(text: str) -> set[str]:
    return {t for t in re.findall(r"\]\(([^)\s]+)\)", text) if t not in EACH_OTHER}


def main() -> int:
    zh, en = (p.read_text(encoding="utf-8") for p in PAIR)
    problems = []
    a, b = sections(zh), sections(en)
    if len(a) != len(b):
        problems.append(f"sections: README.md has {len(a) - 1}, README.en.md has {len(b) - 1}")
    for sa, sb in zip(a, b):
        where = f"{sa['title']} / {sb['title']}"
        if sa["rows"] != sb["rows"]:
            problems.append(f"{where}: {sa['rows']} table rows vs {sb['rows']}")
        if len(sa["blocks"]) != len(sb["blocks"]):
            problems.append(f"{where}: {len(sa['blocks'])} code blocks vs {len(sb['blocks'])}")
        for i, (ba, bb) in enumerate(zip(sa["blocks"], sb["blocks"])):
            la = [command_words(l) for l in ba if command_words(l)]
            lb = [command_words(l) for l in bb if command_words(l)]
            if la != lb:
                problems.append(f"{where}: code block {i + 1} differs: {la} vs {lb}")
    for target in sorted(links(zh) ^ links(en)):
        problems.append(f"link only in {'README.md' if target in links(zh) else 'README.en.md'}: {target}")
    for p in problems:
        print(p)
    print(f"readme check: {len(problems)} problem(s)")
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())
