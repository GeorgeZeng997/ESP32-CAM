import re
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

REPO_ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(REPO_ROOT / "tools"))

import frames_to_mp4  # noqa: E402

SKIP_DIRS = {".git", ".pio", ".pioenvs", ".piolibdeps", "__pycache__", ".venv", "build"}
SKIP_SUFFIXES = {".exe", ".out", ".o", ".obj", ".bin", ".elf", ".pyc"}


class TestFramesToMp4(unittest.TestCase):
    def test_load_manifest_and_estimate_fps(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            session = Path(tmp) / "run_0001"
            session.mkdir()
            for i in range(3):
                (session / f"frame_{i:06d}.jpg").write_bytes(b"\xff\xd8\xff\xd9")

            manifest = (
                "frame_index,filename,uptime_ms,bytes,width,height\n"
                "0,frame_000000.jpg,1000,4,800,600\n"
                "1,frame_000001.jpg,1200,4,800,600\n"
                "2,frame_000002.jpg,1400,4,800,600\n"
                "3,../outside.jpg,1600,4,800,600\n"
                "4,missing.jpg,1800,4,800,600\n"
            )
            (session / "manifest.csv").write_text(manifest, encoding="utf-8")

            records = frames_to_mp4.load_manifest(session)
            self.assertEqual(len(records), 3)
            self.assertAlmostEqual(frames_to_mp4.estimate_fps(records), 5.0, places=2)

            concat_script = frames_to_mp4.build_ffconcat_script(session, records)
            self.assertIn("ffconcat version 1.0", concat_script)
            self.assertEqual(concat_script.count("duration 0.2000"), 3)

            rc = frames_to_mp4.main([str(session), "--dry-run"])
            self.assertEqual(rc, 0)

    def test_malformed_csv_bom_truncated_rows_and_zero_byte_frames(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            session = Path(tmp) / "run_0002"
            session.mkdir()
            (session / "frame_000000.jpg").write_bytes(b"\xff\xd8\xff\xd9")
            (session / "frame_000001.jpg").write_bytes(b"\xff\xd8\xff\xd9")
            (session / "frame_000002.jpg").write_bytes(b"")  # 0-byte power-loss stub

            # UTF-8 BOM + truncated row (missing filename -> None) + negative values + NUL + duplicate
            raw_bytes = (
                b"\xef\xbb\xbf"
                b"frame_index,filename,uptime_ms,bytes,width,height\n"
                b"0,frame_000000.jpg,1000,4,800,600\n"
                b"0,frame_000000.jpg,1000,4,800,600\n"
                b"12\n"
                b"1,frame_000001.jpg,1250,4,800,600\n"
                b"2,frame_000002.jpg,1500,0,800,600\n"
                b"-1,frame_000000.jpg,2000,4,800,600\n"
                b"3,frame_000000.jpg,-50,4,800,600\n"
                b"4,sub/frame_000000.jpg,2000,4,800,600\n"
                b"5,bad\x00name.jpg,2200,4,800,600\n"
                b"6,corrupt_\xff\xfe_tail"
            )
            (session / "manifest.csv").write_bytes(raw_bytes)

            records = frames_to_mp4.load_manifest(session)
            self.assertEqual(len(records), 2)
            self.assertEqual([r.frame_index for r in records], [0, 1])
            self.assertAlmostEqual(frames_to_mp4.estimate_fps(records), 4.0, places=2)

    def test_backwards_timestamps_and_single_frame_session(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            session = Path(tmp) / "run_0003"
            session.mkdir()
            for i in range(5):
                (session / f"frame_{i:06d}.jpg").write_bytes(b"\xff\xd8\xff\xd9")

            # Timestamp jumps backwards between frame 2 (1400) and frame 3 (500)
            manifest = (
                "frame_index,filename,uptime_ms,bytes,width,height\n"
                "0,frame_000000.jpg,1000,4,800,600\n"
                "1,frame_000001.jpg,1200,4,800,600\n"
                "2,frame_000002.jpg,1400,4,800,600\n"
                "3,frame_000003.jpg,500,4,800,600\n"
                "4,frame_000004.jpg,700,4,800,600\n"
            )
            (session / "manifest.csv").write_text(manifest, encoding="utf-8")

            records = frames_to_mp4.load_manifest(session)
            fps = frames_to_mp4.estimate_fps(records)
            self.assertAlmostEqual(fps, 5.0, places=2)

            script = frames_to_mp4.build_ffconcat_script(session, records, default_fps=fps)
            # Negative delta (500 - 1400) must fall back to 0.2000s, never negative
            self.assertNotIn("duration -", script)
            self.assertEqual(script.count("duration 0.2000"), 5)

            # Single-frame session
            single = [records[0]]
            self.assertAlmostEqual(frames_to_mp4.estimate_fps(single, default_fps=8.0), 8.0, places=2)
            single_script = frames_to_mp4.build_ffconcat_script(session, single, default_fps=5.0)
            self.assertEqual(single_script.count("file '"), 2)
            self.assertEqual(single_script.count("duration 0.2000"), 1)

    def test_empty_and_missing_directories_and_invalid_fps(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            empty_dir = Path(tmp) / "empty_run"
            empty_dir.mkdir()
            self.assertEqual(frames_to_mp4.main([str(empty_dir), "--dry-run"]), 1)
            self.assertEqual(frames_to_mp4.main([str(Path(tmp) / "missing_dir"), "--dry-run"]), 1)

            (empty_dir / "frame_000000.jpg").write_bytes(b"\xff\xd8\xff\xd9")
            self.assertEqual(frames_to_mp4.main([str(empty_dir), "--fps", "0", "--dry-run"]), 1)
            self.assertEqual(frames_to_mp4.main([str(empty_dir), "--fps", "-5", "--dry-run"]), 1)
            self.assertEqual(frames_to_mp4.main([str(empty_dir), "--fps", "nan", "--dry-run"]), 1)
            self.assertEqual(frames_to_mp4.main([str(empty_dir), "--fps", "inf", "--dry-run"]), 1)

    def test_spaces_quotes_unicode_paths_mocked_ffmpeg_and_cleanup(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            # Directory name with spaces, single quote, dot, and Unicode (CJK via escapes)
            folder_name = "cam's \u6d4b\u8bd5 clip.v1"
            session = Path(tmp) / folder_name
            session.mkdir()
            for i in range(2):
                (session / f"frame_{i:06d}.jpg").write_bytes(b"\xff\xd8\xff\xd9")

            manifest = (
                "frame_index,filename,uptime_ms,bytes,width,height\n"
                "0,frame_000000.jpg,1000,4,800,600\n"
                "1,frame_000001.jpg,1500,4,800,600\n"
            )
            (session / "manifest.csv").write_text(manifest, encoding="utf-8")

            captured_concat_path: list[Path] = []
            captured_concat_text: list[str] = []
            captured_cmd: list[list[str]] = []

            def fake_run(cmd, **kwargs):
                self.assertIsInstance(cmd, list)
                self.assertFalse(kwargs.get("shell", False))
                captured_cmd.append(cmd)
                idx_i = cmd.index("-i") + 1
                concat_file = Path(cmd[idx_i])
                self.assertTrue(concat_file.is_file())
                captured_concat_path.append(concat_file)
                captured_concat_text.append(concat_file.read_text(encoding="utf-8"))
                return subprocess.CompletedProcess(cmd, 0)

            with mock.patch.object(frames_to_mp4.shutil, "which", return_value="/usr/bin/ffmpeg"):
                with mock.patch.object(frames_to_mp4.subprocess, "run", side_effect=fake_run):
                    rc = frames_to_mp4.main([str(session)])

            self.assertEqual(rc, 0)
            self.assertEqual(len(captured_concat_path), 1)
            # Temporary concat script must be cleaned up after ffmpeg completes
            self.assertFalse(captured_concat_path[0].exists())
            # Single quote escaped as '\'' and Unicode preserved in UTF-8 ffconcat
            self.assertIn("cam'\\''s \u6d4b\u8bd5 clip.v1/frame_000000.jpg", captured_concat_text[0])
            self.assertIn("duration 0.5000", captured_concat_text[0])
            # Default output preserves dotted dir name (<folder>.mp4)
            expected_out = str((session.parent / f"{folder_name}.mp4").resolve())
            self.assertEqual(captured_cmd[0][-1], expected_out)

    def test_ffmpeg_failure_propagates_exit_code_and_cleans_temp_file(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            session = Path(tmp) / "run_err"
            session.mkdir()
            (session / "frame_000000.jpg").write_bytes(b"\xff\xd8\xff\xd9")

            seen_concat: list[Path] = []

            def failing_run(cmd, **kwargs):
                self.assertFalse(kwargs.get("shell", False))
                seen_concat.append(Path(cmd[cmd.index("-i") + 1]))
                return subprocess.CompletedProcess(cmd, 17)

            with mock.patch.object(frames_to_mp4.shutil, "which", return_value="/usr/bin/ffmpeg"):
                with mock.patch.object(frames_to_mp4.subprocess, "run", side_effect=failing_run):
                    rc = frames_to_mp4.main([str(session), "--fps", "10"])

            self.assertEqual(rc, 17)
            self.assertEqual(len(seen_concat), 1)
            self.assertFalse(seen_concat[0].exists())

            with mock.patch.object(frames_to_mp4.shutil, "which", return_value=None):
                self.assertEqual(frames_to_mp4.main([str(session)]), 2)

    def test_fallback_unindexed_frames_natural_sort(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            session = Path(tmp) / "run_legacy"
            session.mkdir()
            (session / "frame_10.jpg").write_bytes(b"\xff\xd8\xff\xd9")
            (session / "frame_2.jpg").write_bytes(b"\xff\xd8\xff\xd9")
            (session / "frame_100.jpg").write_bytes(b"\xff\xd8\xff\xd9")
            (session / "frame_0.jpg").write_bytes(b"")  # 0-byte stub skipped

            records = frames_to_mp4.discover_unindexed_frames(session)
            self.assertEqual([r.filename for r in records], ["frame_2.jpg", "frame_10.jpg", "frame_100.jpg"])

    def test_repo_hygiene_and_camera_guards(self) -> None:
        cjk_re = re.compile(r"[\u4e00-\u9fff]")
        for path in REPO_ROOT.rglob("*"):
            if any(part in SKIP_DIRS for part in path.parts) or not path.is_file():
                continue
            if path.suffix.lower() in SKIP_SUFFIXES or path.name == "test_capture_utils":
                continue
            text = path.read_text(encoding="utf-8")
            self.assertIsNone(cjk_re.search(text), f"Unexpected CJK character in {path}")

        pins_header = (REPO_ROOT / "src" / "camera_pins.h").read_text(encoding="utf-8")
        self.assertTrue(pins_header.startswith("#pragma once"))


if __name__ == "__main__":
    unittest.main()
