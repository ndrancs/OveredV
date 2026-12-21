#!/usr/bin/env python3
"""Compose GitHub Release notes for an OveredV tag from CHANGELOG.md.

Extracts the exact ``## [<tag>]`` (or ``## <tag>``) section from CHANGELOG.md.
If a tag has no entry yet, falls back to summarizing git commits since the
previous ``v*`` tag so releases always carry concrete patch notes.
"""

from __future__ import annotations

import argparse
import re
import subprocess
import sys
from pathlib import Path

FOOTER_TEMPLATE = """\
---

### Platform Testing Disclaimer
> OveredV has been developed and tested primarily on **CachyOS** and **SteamOS (Steam Deck)**, with very little testing on **Windows**. Windows builds are provided and CI-compiled, but expect untested issues on Windows.

### Downloads
- **Linux (x86-64, Ubuntu 22.04+ / Steam Deck / CachyOS / Arch / Fedora / Bazzite):** Download **`OveredV-x86_64.AppImage`**, mark executable (`chmod +x` or right-click -> Properties -> Executable), and double-click it.
- **Windows 10 / 11 (x64, DirectX 12):** Download **`OveredV-win64.zip`**, extract it, and double-click **`OveredV.exe`**.

### First-Time Setup & Updating
- **Updating from a previous OveredV release:** Simply replace your `OveredV-x86_64.AppImage` (or `OveredV-win64.zip` folder). Your compiled game modules (`overedv_game.so`/`.dll` and `acvd/overedvd_game.so`/`.dll`), saves, and shader cache stay intact unless a release explicitly notes a rebuild.
- **First-time setup:** Launch OveredV to open the **Overed Hub**, click **Armored Core V** (`BLUS30516` US, auto-updates to `01.03`) and/or **Armored Core: Verdict Day** (`BLUS31194` US, auto-updates to `01.02`) for inline Setup, point it at your own legally dumped PS3 copy + **PS3 firmware** (auto-detected if RPCS3 is installed; official updates and portable build tools download automatically), and click **BUILD GAME** (pass `--setup` anytime to re-open Setup).

### Clean-Room Notice
These release binaries contain **zero copyrighted game files, game code, encryption keys, or Sony PS3 firmware**.
"""


def extract_changelog_section(changelog_text: str, tag: str) -> str | None:
    """Return the markdown body under ``## [<tag>]`` or ``## <tag>`` (stripped), or None."""
    target = tag.strip()
    if not target:
        return None

    heading_re = re.compile(
        r"^##\s+(?:\[([^\]]+)\]|([^\s]+))(?:\s+-\s+.*|\s*)$"
    )
    lines = changelog_text.splitlines()
    start_idx: int | None = None
    end_idx = len(lines)

    for idx, line in enumerate(lines):
        m = heading_re.match(line.strip())
        if not m:
            continue
        found_tag = (m.group(1) or m.group(2) or "").strip()
        if start_idx is None:
            if found_tag == target:
                start_idx = idx + 1
        else:
            end_idx = idx
            break

    if start_idx is None:
        return None

    body_lines = lines[start_idx:end_idx]
    while body_lines and (not body_lines[0].strip() or body_lines[0].strip() == "---"):
        body_lines.pop(0)
    while body_lines and (not body_lines[-1].strip() or body_lines[-1].strip() == "---"):
        body_lines.pop()

    body = "\n".join(body_lines).strip()
    return body or None


def fallback_git_notes(tag: str, repo_dir: Path) -> str:
    """Summarize git commits since the nearest preceding reachable v* tag."""
    try:
        prev_tag: str | None = None
        try:
            desc = subprocess.check_output(
                ["git", "-C", str(repo_dir), "describe", "--tags", "--abbrev=0", "--match", "v*", "HEAD^"],
                text=True,
                stderr=subprocess.DEVNULL,
            ).strip()
            if desc and desc != tag:
                prev_tag = desc
        except (OSError, subprocess.CalledProcessError):
            prev_tag = None

        if prev_tag is None:
            tags_raw = subprocess.check_output(
                ["git", "-C", str(repo_dir), "tag", "--merged", "HEAD", "-l", "v*", "--sort=-creatordate"],
                text=True,
                stderr=subprocess.DEVNULL,
            )
            for t in (line.strip() for line in tags_raw.splitlines() if line.strip()):
                if t != tag:
                    prev_tag = t
                    break

        rev_range = f"{prev_tag}..HEAD" if prev_tag else "HEAD~10..HEAD"
        commits = subprocess.check_output(
            ["git", "-C", str(repo_dir), "log", "--no-merges", "--pretty=format:- %s (%h)", rev_range],
            text=True,
            stderr=subprocess.DEVNULL,
        ).strip()
        if commits:
            return commits
    except (OSError, subprocess.CalledProcessError):
        pass
    return f"- Maintenance release `{tag}` (see commit history for details)."


def compose_release_notes(tag: str, changelog_text: str, repo_dir: Path | None = None) -> str:
    """Build the full GitHub Release markdown document for ``tag``."""
    section = extract_changelog_section(changelog_text, tag)
    if not section:
        section = fallback_git_notes(tag, repo_dir or Path.cwd())

    return f"## Patch Notes — OveredV `{tag}`\n\n{section}\n\n{FOOTER_TEMPLATE}"


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description="Generate GitHub Release notes from CHANGELOG.md")
    ap.add_argument("--tag", required=True, help="Release tag (e.g. v0.2.7-beta)")
    ap.add_argument("--changelog", default="CHANGELOG.md", help="Path to CHANGELOG.md")
    ap.add_argument("--repo", default=".", help="Git repository root for fallback log")
    ap.add_argument("--out", default="-", help="Output markdown file path (or '-' for stdout)")
    args = ap.parse_args(argv)

    changelog_path = Path(args.changelog)
    changelog_text = changelog_path.read_text(encoding="utf-8") if changelog_path.is_file() else ""
    notes = compose_release_notes(args.tag, changelog_text, Path(args.repo))

    if args.out == "-":
        sys.stdout.write(notes)
    else:
        out_path = Path(args.out)
        out_path.parent.mkdir(parents=True, exist_ok=True)
        out_path.write_text(notes, encoding="utf-8")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
