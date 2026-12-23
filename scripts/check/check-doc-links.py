#!/usr/bin/env python3
"""Validate local Markdown file links and GitHub-style line anchors.

Default scope is tracked Markdown outside docs/plans/ and third_party/. Historical
plans can contain absolute links into old worktrees, so they are intentionally
not part of the default reader-facing docs check.
"""

from __future__ import annotations

import argparse
import os
import re
import subprocess
import sys
from pathlib import Path
from urllib.parse import unquote


LINK_RE = re.compile(r"(!?)\[([^\]\n]+)\]\(([^)\n]+)\)")
LINE_ANCHOR_RE = re.compile(r"^L([0-9]+)(?:-L?[0-9]+)?$")
EXTERNAL_SCHEME_RE = re.compile(r"^[A-Za-z][A-Za-z0-9+.-]*:")
TYPE_NAME_RE = re.compile(r"^[A-Z][A-Za-z0-9_]*$")
TYPEDEF_START_RE = re.compile(r"^\s*typedef\s+(struct|enum|union)\b")
FUNCTION_LABEL_RE = re.compile(r"^([A-Za-z_][A-Za-z0-9_]*)\s*\(\)$")


def repo_root() -> Path:
    out = subprocess.check_output(["git", "rev-parse", "--show-toplevel"], text=True)
    return Path(out.strip())


def default_markdown_files(root: Path) -> list[Path]:
    out = subprocess.check_output(
        ["git", "ls-files", "*.md", ":(exclude)docs/plans/**", ":(exclude)third_party/**"],
        cwd=root,
        text=True,
    )
    return dedupe_paths([root / line for line in out.splitlines() if line])


def dedupe_paths(paths: list[Path]) -> list[Path]:
    by_real: dict[Path, Path] = {}
    order: list[Path] = []
    for path in paths:
        real = path.resolve()
        if real not in by_real:
            by_real[real] = path
            order.append(real)
            continue
        if by_real[real].is_symlink() and not path.is_symlink():
            by_real[real] = path
    return [by_real[real] for real in order]


def strip_link_destination(raw: str) -> str:
    s = raw.strip()
    if not s:
        return s
    if s[0] == "<":
        end = s.find(">")
        return s[1:end] if end >= 0 else s[1:]
    # CommonMark allows an optional title after whitespace. Paths with spaces
    # should use the <...> form above.
    return s.split(None, 1)[0]


def normalize_label(label: str) -> str:
    s = re.sub(r"<[^>]*>", "", label)
    s = s.replace("`", "")
    s = s.replace("\\[", "[").replace("\\]", "]")
    return " ".join(s.strip().split())


def normalize_line(line: str) -> str:
    return " ".join(line.strip().split())


def is_external(target: str) -> bool:
    return bool(EXTERNAL_SCHEME_RE.match(target))


def split_target(target: str) -> tuple[str, str]:
    if "#" not in target:
        return target, ""
    path_part, anchor = target.split("#", 1)
    return path_part, anchor


MARKDOWN_ESCAPED_PUNCTUATION_RE = re.compile(
    r"\\([!\"#$%&'()*+,\-./:;<=>?@\[\\\]^_`{|}~])"
)


def decode_link_path(path: str) -> str:
    """Decode URL escapes and Markdown backslash escapes in a link path."""
    return MARKDOWN_ESCAPED_PUNCTUATION_RE.sub(r"\1", unquote(path))


def find_ancestor_link_target(
    source_file: Path, target_path: Path, root: Path
) -> Path | None:
    """Find a missing link target by trying the source dir and its parents.

    Markdown links are normally relative to the document, but some generated
    or moved README variants carry paths that were written relative to the
    repository root. Repair those links by trying the source directory first,
    then each parent through (and including) the repository root. Never search
    above the repository root or accept a target outside it.
    """
    source_dir = source_file.parent.resolve()
    root = root.resolve()
    try:
        source_dir.relative_to(root)
    except ValueError:
        return None

    candidate_dir = source_dir
    while True:
        candidate = (candidate_dir / target_path).resolve()
        try:
            candidate.relative_to(root)
        except ValueError:
            pass
        else:
            if candidate.exists():
                return candidate

        if candidate_dir == root:
            return None
        candidate_dir = candidate_dir.parent


def rewrite_link_destination(raw: str, new_path: str) -> str:
    """Replace only a Markdown link's destination path, preserving anchors/titles."""
    leading_len = len(raw) - len(raw.lstrip())
    trailing_len = len(raw) - len(raw.rstrip())
    leading = raw[:leading_len]
    trailing = raw[len(raw) - trailing_len :] if trailing_len else ""
    core_end = len(raw) - trailing_len if trailing_len else len(raw)
    core = raw[leading_len:core_end]

    if core.startswith("<"):
        close = core.find(">", 1)
        if close < 0:
            return raw
        destination = core[1:close]
        _, anchor = split_target(destination)
        replacement = "<" + new_path + (f"#{anchor}" if anchor else "") + ">"
        return leading + replacement + core[close + 1 :] + trailing

    parts = core.split(None, 1)
    destination = parts[0]
    _, anchor = split_target(destination)
    replacement = new_path + (f"#{anchor}" if anchor else "")
    if len(parts) == 2:
        replacement += " " + parts[1]
    return leading + replacement + trailing


def is_typedef_anchor_ok(lines: list[str], line_idx: int, label: str) -> bool:
    if not TYPE_NAME_RE.match(label):
        return False
    if line_idx < 0 or line_idx >= len(lines):
        return False
    if not TYPEDEF_START_RE.search(lines[line_idx]):
        return False

    depth = 0
    saw_open = False
    for idx in range(line_idx, min(len(lines), line_idx + 200)):
        line = lines[idx]
        if label in line:
            return True
        if "{" in line:
            saw_open = True
        depth += line.count("{") - line.count("}")
        if saw_open and depth <= 0 and idx > line_idx and ";" in line:
            return False
    return False


def is_function_anchor_ok(line: str, label: str) -> bool:
    match = FUNCTION_LABEL_RE.match(label)
    if not match:
        return False
    return bool(re.search(r"\b" + re.escape(match.group(1)) + r"\s*\(", line))


def anchor_line_accepts_label(lines: list[str], line_idx: int, label_norm: str) -> bool:
    """Whether validate_line_anchor() would accept `lines[line_idx]` for `label_norm`."""
    linked_line = normalize_line(lines[line_idx])
    if label_norm and label_norm in linked_line:
        return True
    if is_function_anchor_ok(linked_line, label_norm):
        return True
    return is_typedef_anchor_ok(lines, line_idx, label_norm)


def find_anchor_line(lines: list[str], label_norm: str, old_line_no: int) -> int | None:
    """Line number (1-based) this label's anchor should point at now, or None.

    Nearly every broken anchor in this repo is line drift: the target moved
    when lines were inserted above it. Ranking prefers a declaration line over
    a comment that merely mentions the label, then the candidate closest to
    the stale anchor — drift is local, so the nearest match is the one that
    moved. Returns None when the label appears nowhere in the file (a genuine
    dead link, which is not this function's to guess at) or when the match is
    ambiguous between two equally-close declarations.
    """
    if not label_norm:
        return None

    candidates = [
        idx + 1 for idx in range(len(lines)) if anchor_line_accepts_label(lines, idx, label_norm)
    ]
    if not candidates:
        return None

    def rank(line_no: int) -> tuple[int, int, int]:
        text = normalize_line(lines[line_no - 1])
        is_comment = 1 if text.startswith(("*", "//", "/*")) else 0
        return (is_comment, abs(line_no - old_line_no), line_no)

    candidates.sort(key=rank)
    if len(candidates) > 1 and rank(candidates[0])[:2] == rank(candidates[1])[:2]:
        return None  # two equally good targets: a human picks
    return candidates[0]


def repoint_line_anchor(target_file: Path, anchor: str, label: str) -> int | None:
    """The line `anchor` should have pointed at in `target_file`, or None."""
    m = LINE_ANCHOR_RE.match(anchor)
    if not m or "-" in anchor:
        return None
    try:
        lines = target_file.read_text(encoding="utf-8").splitlines()
    except (UnicodeDecodeError, OSError):
        return None
    new_line = find_anchor_line(lines, normalize_label(label), int(m.group(1)))
    return new_line if new_line != int(m.group(1)) else None


def validate_line_anchor(
    *,
    source_file: Path,
    source_line_no: int,
    target_file: Path,
    anchor: str,
    label: str,
) -> str | None:
    m = LINE_ANCHOR_RE.match(anchor)
    if not m:
        return None
    if "-" in anchor:
        return (
            f"{source_file}:{source_line_no}: use a single-line anchor, not #{anchor}: "
            f"{target_file}"
        )

    line_no = int(m.group(1))
    try:
        lines = target_file.read_text(encoding="utf-8").splitlines()
    except UnicodeDecodeError:
        return f"{source_file}:{source_line_no}: cannot read linked file as UTF-8: {target_file}"

    if line_no < 1 or line_no > len(lines):
        return (
            f"{source_file}:{source_line_no}: #{anchor} is outside {target_file} "
            f"({len(lines)} lines)"
        )

    label_norm = normalize_label(label)
    linked_line = normalize_line(lines[line_no - 1])
    if label_norm and label_norm in linked_line:
        return None
    if is_function_anchor_ok(linked_line, label_norm):
        return None
    if is_typedef_anchor_ok(lines, line_no - 1, label_norm):
        return None

    return (
        f"{source_file}:{source_line_no}: link label {label_norm!r} is not on "
        f"{target_file}#{anchor}: {linked_line!r}"
    )


def validate_file(
    path: Path,
    root: Path,
    errors: list[str],
    strip: bool = False,
    repoint: bool = False,
    repointed: list[str] | None = None,
    rewrite_paths: bool = False,
    rewritten_paths: list[str] | None = None,
) -> int:
    link_count = 0
    try:
        content = path.read_text(encoding="utf-8")
    except UnicodeDecodeError:
        errors.append(f"{path}: cannot read Markdown file as UTF-8")
        return 0

    lines = content.splitlines()
    modified = False
    new_lines: list[str] = []
    in_fence = False

    for line_no, line in enumerate(lines, 1):
        stripped = line.lstrip()
        if stripped.startswith("```") or stripped.startswith("~~~"):
            in_fence = not in_fence
            new_lines.append(line)
            continue
        if in_fence:
            new_lines.append(line)
            continue

        matches = list(LINK_RE.finditer(line))
        if not matches:
            new_lines.append(line)
            continue

        current_line = line
        for match in reversed(matches):
            label = match.group(2)
            target = strip_link_destination(match.group(3))

            if not target:
                continue

            if "file://" in target.lower():
                err = f"{path}:{line_no}: link contains local absolute path: {target}"
                errors.append(err)
                if strip:
                    start, end = match.span()
                    current_line = current_line[:start] + match.group(2) + current_line[end:]
                    modified = True
                continue

            if is_external(target):
                continue

            target_path_raw, anchor = split_target(target)
            # Same-document heading anchors are intentionally ignored; heading
            # validation is a separate problem from file/line-link validation.
            if not target_path_raw and not anchor.startswith("L"):
                continue

            link_count += 1
            target_path = Path(decode_link_path(target_path_raw)) if target_path_raw else path
            if not target_path.is_absolute():
                target_path = (path.parent / target_path).resolve()

            if rewrite_paths and target_path_raw and not target_path.exists():
                ancestor_target = find_ancestor_link_target(
                    path,
                    Path(decode_link_path(target_path_raw)),
                    root,
                )
                if ancestor_target is not None:
                    new_path = os.path.relpath(ancestor_target, path.parent).replace("\\", "/")
                    start, end = match.span()
                    new_dest = rewrite_link_destination(match.group(3), new_path)
                    current_line = (
                        current_line[:start]
                        + f"{match.group(1)}[{match.group(2)}]({new_dest})"
                        + current_line[end:]
                    )
                    modified = True
                    if rewritten_paths is not None:
                        rewritten_paths.append(
                            f"{path}:{line_no}: {target_path_raw} -> {new_path}"
                        )
                    continue

            if target_path_raw.endswith((".c", ".h")):
                try:
                    is_in_docs = "docs" in path.relative_to(root).parts
                except ValueError:
                    is_in_docs = False
                if is_in_docs and not target_path_raw.startswith("../"):
                    err = f"{path}:{line_no}: link to .c/.h file must start with ../: {target}"
                    errors.append(err)
                    if strip:
                        start, end = match.span()
                        current_line = current_line[:start] + match.group(2) + current_line[end:]
                        modified = True
                    continue

            err = None
            if not target_path.exists():
                err = f"{path}:{line_no}: linked path does not exist: {target}"
            elif anchor.startswith("L"):
                err = validate_line_anchor(
                    source_file=path,
                    source_line_no=line_no,
                    target_file=target_path,
                    anchor=anchor,
                    label=label,
                )

            if err is not None and repoint and anchor.startswith("L") and target_path.exists():
                # Repair the anchor in place rather than dropping the link:
                # a drifted line number is a stale coordinate, not a dead
                # reference, and stripping one loses information the file
                # still holds.
                new_line_no = repoint_line_anchor(target_path, anchor, label)
                if new_line_no is not None:
                    start, end = match.span()
                    new_dest = match.group(3).replace(f"#{anchor}", f"#L{new_line_no}", 1)
                    current_line = (
                        current_line[:start]
                        + f"{match.group(1)}[{match.group(2)}]({new_dest})"
                        + current_line[end:]
                    )
                    modified = True
                    if repointed is not None:
                        repointed.append(
                            f"{path}:{line_no}: {normalize_label(label)} "
                            f"#{anchor} -> #L{new_line_no}"
                        )
                    continue

            if err is not None:
                errors.append(err)
                if strip:
                    start, end = match.span()
                    current_line = current_line[:start] + match.group(2) + current_line[end:]
                    modified = True

        new_lines.append(current_line)

    if (strip or repoint or rewrite_paths) and modified:
        new_content = "\n".join(new_lines)
        if content.endswith("\n"):
            new_content += "\n"
        path.write_text(new_content, encoding="utf-8")

    return link_count


def main(argv: list[str]) -> int:
    root = repo_root()
    parser = argparse.ArgumentParser(
        description="Validate local Markdown file links and GitHub-style line anchors."
    )
    parser.add_argument(
        "--strip",
        action="store_true",
        help="Strip the link destination from failing links, leaving only the label.",
    )
    parser.add_argument(
        "--repoint",
        action="store_true",
        help="Repair failing line anchors in place by relocating the label in the "
        "linked file. Touches only links that already fail; links it cannot "
        "resolve are still reported.",
    )
    parser.add_argument(
        "--rewrite-paths",
        action="store_true",
        help="Repair missing local link paths in place by searching from the "
        "Markdown file's directory through each parent up to the repository root.",
    )
    parser.add_argument(
        "files",
        nargs="*",
        help="Files to validate.",
    )
    args = parser.parse_args(argv)

    if args.files:
        files = [(Path(arg) if Path(arg).is_absolute() else root / arg) for arg in args.files]
    else:
        files = default_markdown_files(root)

    print("    Checking Markdown doc links...", flush=True)

    errors: list[str] = []
    repointed: list[str] = []
    rewritten_paths: list[str] = []
    link_count = 0
    for path in files:
        if not path.exists():
            errors.append(f"{path}: Markdown file does not exist")
            continue
        if path.is_dir():
            continue
        link_count += validate_file(
            path.resolve(),
            root,
            errors,
            strip=args.strip,
            repoint=args.repoint,
            repointed=repointed,
            rewrite_paths=args.rewrite_paths,
            rewritten_paths=rewritten_paths,
        )

    if repointed:
        print(f"    repointed {len(repointed)} drifted line anchor(s):")
        for entry in repointed:
            try:
                display = str(Path(entry).relative_to(root))
            except (ValueError, OSError):
                display = entry
            print(f"      {display}")

    if rewritten_paths:
        print(f"    rewrote {len(rewritten_paths)} repo-relative link path(s):")
        for entry in rewritten_paths:
            print(f"      {entry}")

    if errors:
        print("    ERROR: invalid Markdown links:", file=sys.stderr)
        for err in errors:
            try:
                display = str(Path(err).relative_to(root))
            except (ValueError, OSError):
                display = err
            print(f"    {display}", file=sys.stderr)
        print("\n    Fix suggestions:", file=sys.stderr)
        print("      - Try automatic repair: `make fix-docs-links`", file=sys.stderr)
        print("      - Strip broken links: `./scripts/check/check-doc-links.py --strip`", file=sys.stderr)
        print("      - Regenerate identifier links: `./scripts/link-doc-identifiers.py --write`", file=sys.stderr)
        return 1

    print(f"    check-docs-links OK ({len(files)} files, {link_count} local file/line links)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
