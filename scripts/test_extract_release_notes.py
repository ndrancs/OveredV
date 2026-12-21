#!/usr/bin/env python3
"""Unit tests for scripts/extract_release_notes.py."""

from __future__ import annotations

import re
import sys
import unittest
from pathlib import Path
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parent))
import extract_release_notes as ern  # noqa: E402

SAMPLE_CHANGELOG = """\
# Changelog

## [v0.1.10-alpha] - 2026-12-10

- Tenth alpha note.

---

## [v0.1.1-alpha] - 2026-12-05

### Setup
- Added ISO extraction.
- Added Sony Update 01.03 auto-install.

---

## v0.1.0-alpha

- Initial release.
"""


class ExtractReleaseNotesTests(unittest.TestCase):
    def test_extracts_exact_bracketed_tag_without_prefix_collision(self) -> None:
        sec = ern.extract_changelog_section(SAMPLE_CHANGELOG, "v0.1.1-alpha")
        self.assertIsNotNone(sec)
        assert sec is not None
        self.assertIn("Added ISO extraction.", sec)
        self.assertNotIn("Tenth alpha note.", sec)
        self.assertNotIn("Initial release.", sec)

    def test_extracts_unbracketed_last_section(self) -> None:
        sec = ern.extract_changelog_section(SAMPLE_CHANGELOG, "v0.1.0-alpha")
        self.assertEqual(sec, "- Initial release.")

    def test_returns_none_for_missing_tag(self) -> None:
        self.assertIsNone(ern.extract_changelog_section(SAMPLE_CHANGELOG, "v9.9.9-alpha"))

    def test_compose_includes_patch_notes_and_disclaimer(self) -> None:
        doc = ern.compose_release_notes("v0.1.1-alpha", SAMPLE_CHANGELOG)
        self.assertTrue(doc.startswith("## Patch Notes — OveredV `v0.1.1-alpha`"))
        self.assertIn("Added ISO extraction.", doc)
        self.assertIn("CachyOS", doc)
        self.assertIn("SteamOS", doc)
        self.assertIn("Clean-Room Notice", doc)

    def test_fallback_uses_preceding_reachable_tag(self) -> None:
        with patch.object(
            ern.subprocess,
            "check_output",
            side_effect=["v0.1.7-alpha\n", "- Fix menu navigation (abc1234)\n"],
        ) as run:
            out = ern.fallback_git_notes("v0.1.8-alpha", Path("."))
            self.assertEqual(out, "- Fix menu navigation (abc1234)")
            self.assertIn("HEAD^", run.call_args_list[0].args[0])
            self.assertEqual(run.call_args_list[1].args[0][-1], "v0.1.7-alpha..HEAD")

    def test_repo_changelog_has_all_released_versions(self) -> None:
        repo_root = Path(__file__).resolve().parent.parent
        changelog = (repo_root / "CHANGELOG.md").read_text(encoding="utf-8")
        for tag in (
            "v0.8.2-beta",
            "v0.8.1-beta",
            "v0.8.0-beta",
            "v0.7.2-beta",
            "v0.7.1-beta",
            "v0.7.0-beta",
            "v0.6.6-beta",
            "v0.6.5-beta",
            "v0.6.4-beta",
            "v0.6.3-beta",
            "v0.6.2-beta",
            "v0.6.1-beta",
            "v0.6.0-beta",
            "v0.5.0-beta",
            "v0.4.1-beta",
            "v0.4.0-beta",
            "v0.3.10-beta",
            "v0.3.9-beta",
            "v0.3.8-beta",
            "v0.3.7-beta",
            "v0.3.6-beta",
            "v0.3.5-beta",
            "v0.3.4-beta",
            "v0.3.3-beta",
            "v0.3.2-beta",
            "v0.3.1-beta",
            "v0.3.0-beta",
            "v0.2.10-beta",
            "v0.2.9-beta",
            "v0.2.8-beta",
            "v0.2.7-beta",
            "v0.2.6-beta",
            "v0.2.5-beta",
            "v0.2.4-beta",
            "v0.2.3-beta",
            "v0.2.2-beta",
            "v0.2.1-beta",
            "v0.2.0-beta",
            "v0.1.8-alpha",
            "v0.1.7-alpha",
            "v0.1.6-alpha",
            "v0.1.5-alpha",
            "v0.1.4-alpha",
            "v0.1.3-alpha",
            "v0.1.2-alpha",
            "v0.1.1-alpha",
            "v0.1.0-alpha",
        ):
            sec = ern.extract_changelog_section(changelog, tag)
            self.assertIsNotNone(sec, f"Missing CHANGELOG.md section for {tag}")
            assert sec is not None
            self.assertGreater(len(sec), 20, f"CHANGELOG.md section too short for {tag}")

    def test_welcome_screen_notes_match_current_version(self) -> None:
        repo_root = Path(__file__).resolve().parent.parent
        cmake_txt = (repo_root / "port" / "CMakeLists.txt").read_text(encoding="utf-8")
        m_ver = re.search(r"^\s*VERSION\s+(\d+\.\d+\.\d+)\b", cmake_txt, re.MULTILINE)
        self.assertIsNotNone(m_ver, "Could not find project VERSION in port/CMakeLists.txt")
        assert m_ver is not None
        expected_tag = f"v{m_ver.group(1)}-beta"

        changelog = (repo_root / "CHANGELOG.md").read_text(encoding="utf-8")
        self.assertIsNotNone(
            ern.extract_changelog_section(changelog, expected_tag),
            f"CHANGELOG.md is missing a section for {expected_tag}",
        )

        welcome_h = (repo_root / "port" / "acv_welcome.h").read_text(encoding="utf-8")
        m_wver = re.search(r'#define\s+OVEREDV_VERSION_STR\s+"([^"]+)"', welcome_h)
        m_notes = re.search(r'kWelcomeNotesVersion\s*=\s*"([^"]+)"', welcome_h)
        self.assertIsNotNone(m_wver, "OVEREDV_VERSION_STR missing from port/acv_welcome.h")
        self.assertIsNotNone(m_notes, "kWelcomeNotesVersion missing from port/acv_welcome.h")
        assert m_wver is not None and m_notes is not None
        self.assertEqual(
            m_wver.group(1),
            expected_tag,
            f"port/acv_welcome.h OVEREDV_VERSION_STR ({m_wver.group(1)}) != {expected_tag}",
        )
        self.assertEqual(
            m_notes.group(1),
            expected_tag,
            f"port/acv_welcome.h kWelcomeNotesVersion ({m_notes.group(1)}) != {expected_tag} — "
            f"update kWelcomeNoticeBodyText release notes for {expected_tag}!",
        )


if __name__ == "__main__":
    unittest.main()
