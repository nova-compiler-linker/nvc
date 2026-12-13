#!/usr/bin/env python3
"""Check the self-contained Nova 1.0 specification.

Run from anywhere:
    python3 tools/spec/check_spec.py
"""

from __future__ import annotations

import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SPEC = ROOT / "docs" / "spec" / "Nova语言规范-1.0.md"


def main() -> int:
    if not SPEC.is_file():
        print(f"missing spec: {SPEC}")
        return 2

    text = SPEC.read_text(encoding="utf-8")
    errors: list[str] = []
    warnings: list[str] = []

    if "\r" in text:
        errors.append("spec contains CR characters; use LF line endings")

    fences = sum(1 for line in text.splitlines() if line.startswith("```"))
    if fences % 2:
        errors.append(f"unbalanced code fences: {fences}")

    # Clause headings and internal references.
    headings = set(
        re.findall(
            r"^#{2,4}\s+([0-9]+(?:\.[0-9]+)*|[A-F](?:\.[0-9]+)?)\s",
            text,
            re.MULTILINE,
        )
    )
    refs = set(re.findall(r"§([0-9]+(?:\.[0-9]+)*)", text))
    for ref in sorted(refs, key=lambda s: [int(x) for x in s.split(".")]):
        if ref not in headings:
            errors.append(f"dangling clause reference: §{ref}")

    # Stable tags must be unique. Only heading definitions count; inline
    # examples of tag spelling must not be treated as second definitions.
    tags: list[str] = []
    for line in text.splitlines():
        if line.startswith("#"):
            tags.extend(
                re.findall(r"`\[([a-z][a-z0-9]*(?:\.[a-z0-9]+)*)\]`", line)
            )
    seen: set[str] = set()
    for tag in tags:
        if tag in seen:
            errors.append(f"duplicate clause tag: [{tag}]")
        seen.add(tag)

    # Keyword table must match the front-end keyword table.
    match = re.search(
        r"下列 40 个单词是关键字[^\n]*\n\n```\n(.*?)\n```", text, re.DOTALL
    )
    if not match:
        errors.append("keyword table not found")
    else:
        doc_keywords = match.group(1).split()
        if len(doc_keywords) != 40:
            errors.append(f"keyword table has {len(doc_keywords)} entries, expected 40")
        keywords_def = ROOT / "include" / "nova" / "Lex" / "Keywords.def"
        impl_keywords = re.findall(
            r'NOVA_KEYWORD\("([^"]+)"', keywords_def.read_text(encoding="utf-8")
        )
        if set(doc_keywords) != set(impl_keywords):
            errors.append(
                "keyword table differs from Keywords.def: "
                f"only-doc={sorted(set(doc_keywords) - set(impl_keywords))}, "
                f"only-impl={sorted(set(impl_keywords) - set(doc_keywords))}"
            )

    # Diagnostic codes in the spec must exist in the implementation.
    doc_codes = {
        code.rstrip("-")
        for code in re.findall(r"NOVA-[EWR]-[A-Z][A-Z0-9-]*", text)
    }
    impl_codes: set[str] = set()
    for directory in ("include", "src", "lib", "runtime", "diagnostics", "tests"):
        base = ROOT / directory
        if not base.is_dir():
            continue
        for path in base.rglob("*"):
            if not path.is_file() or path.suffix not in {".h", ".cpp", ".inc", ".def", ".lang"}:
                continue
            try:
                impl_codes.update(
                    code.rstrip("-")
                    for code in re.findall(
                        r"NOVA-[EWR]-[A-Z][A-Z0-9-]*",
                        path.read_text(encoding="utf-8", errors="ignore"),
                    )
                )
            except OSError:
                pass
    missing_in_impl = sorted(doc_codes - impl_codes)
    if missing_in_impl:
        errors.append(f"spec codes not found in implementation: {missing_in_impl}")
    missing_in_doc = sorted(impl_codes - doc_codes)
    if missing_in_doc:
        warnings.append(f"implementation codes not listed in spec: {missing_in_doc}")

    # Forbidden process/status wording.
    forbidden = [
        r"未实现",
        r"尚未",
        r"暂不",
        r"目前",
        r"未来",
        r"待定",
        r"未定(?!义)",
        r"非\s*v1",
        r"草案",
        r"合并版",
        r"2\.0",
        r"旧版",
        r"审计",
        r"FROZEN",
        r"AUD-",
    ]
    for pattern in forbidden:
        for hit in re.finditer(pattern, text):
            line = text.count("\n", 0, hit.start()) + 1
            errors.append(f"forbidden wording at line {line}: {hit.group(0)}")

    for warning in warnings:
        print(f"warning: {warning}")
    for error in errors:
        print(f"error: {error}")
    if errors:
        return 1
    print(f"ok: {SPEC.relative_to(ROOT)} ({len(headings)} headings, {len(refs)} refs)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
