#!/usr/bin/env python3
"""Assemble recorded ESP32-CAM SD session frames (manifest.csv or frame_*.jpg) into an MP4 video."""

from __future__ import annotations

import argparse
import csv
import math
import re
import shutil
import subprocess
import sys
import tempfile
from dataclasses import dataclass
from pathlib import Path
from typing import List, Sequence, Tuple

_FRAME_NUM_RE = re.compile(r"^frame_(\d+)\.jpg$", re.IGNORECASE)


@dataclass(frozen=True)
class FrameRecord:
    frame_index: int
    filename: str
    uptime_ms: int
    size_bytes: int
    width: int
    height: int


def _is_safe_single_filename(fname: str) -> bool:
    if not fname or fname in (".", ".."):
        return False
    if "/" in fname or "\\" in fname or "\x00" in fname or "\r" in fname or "\n" in fname:
        return False
    return Path(fname).name == fname


def load_manifest(session_dir: Path) -> List[FrameRecord]:
    """Parse `<session_dir>/manifest.csv` and keep only valid rows whose non-empty JPEG exists on disk."""
    manifest_path = session_dir / "manifest.csv"
    if not manifest_path.is_file():
        return []

    session_root = session_dir.resolve()
    records: List[FrameRecord] = []
    seen_keys: set[Tuple[int, str]] = set()

    with manifest_path.open("r", encoding="utf-8-sig", errors="replace", newline="") as handle:
        # Skip NUL-corrupted lines (common on FAT32 power loss; also prevents csv.Error on Python <=3.10).
        clean_lines = (line for line in handle if "\x00" not in line)
        reader = csv.DictReader(clean_lines)
        if not reader.fieldnames:
            return []
        while True:
            try:
                row = next(reader)
            except StopIteration:
                break
            except csv.Error:
                continue
            if not isinstance(row, dict):
                continue
            try:
                raw_idx = row.get("frame_index")
                raw_fname = row.get("filename")
                raw_uptime = row.get("uptime_ms")
                raw_bytes = row.get("bytes")
                if not isinstance(raw_fname, str):
                    continue
                idx = int(raw_idx)  # type: ignore[arg-type]
                fname = raw_fname.strip()
                uptime_ms = int(raw_uptime)  # type: ignore[arg-type]
                size_bytes = int(raw_bytes)  # type: ignore[arg-type]
                width = int(row.get("width") or 0)
                height = int(row.get("height") or 0)
            except (AttributeError, KeyError, TypeError, ValueError):
                continue

            if idx < 0 or uptime_ms < 0 or size_bytes < 0 or width < 0 or height < 0:
                continue
            if not _is_safe_single_filename(fname):
                continue

            try:
                candidate = (session_root / fname).resolve()
                if candidate.parent != session_root or not candidate.is_file():
                    continue
                if candidate.stat().st_size <= 0:
                    continue
            except (OSError, ValueError):
                continue

            key = (idx, fname)
            if key in seen_keys:
                continue
            seen_keys.add(key)

            records.append(
                FrameRecord(
                    frame_index=idx,
                    filename=fname,
                    uptime_ms=uptime_ms,
                    size_bytes=size_bytes,
                    width=width,
                    height=height,
                )
            )

    records.sort(key=lambda r: (r.frame_index, r.uptime_ms, r.filename))
    return records


def estimate_fps(records: Sequence[FrameRecord], default_fps: float = 5.0) -> float:
    """Compute effective capture FPS from positive consecutive manifest uptime deltas."""
    safe_default = default_fps if (math.isfinite(default_fps) and default_fps > 0.0) else 5.0
    safe_default = max(0.1, min(60.0, safe_default))
    if len(records) < 2:
        return safe_default

    positive_deltas = [
        records[i + 1].uptime_ms - records[i].uptime_ms
        for i in range(len(records) - 1)
        if records[i + 1].uptime_ms > records[i].uptime_ms
    ]
    if not positive_deltas:
        return safe_default

    total_ms = sum(positive_deltas)
    if total_ms <= 0:
        return safe_default

    fps = (len(positive_deltas) * 1000.0) / float(total_ms)
    return max(0.1, min(60.0, fps))


def escape_ffconcat_path(path: Path) -> str:
    """Resolve and escape a filesystem path for ffmpeg concat demuxer single-quoted syntax."""
    posix_path = path.resolve().as_posix()
    if "\n" in posix_path or "\r" in posix_path or "\x00" in posix_path:
        raise ValueError(f"Unsupported control character in frame path: {posix_path!r}")
    return posix_path.replace("'", "'\\''")


def build_ffconcat_script(session_dir: Path, records: Sequence[FrameRecord], default_fps: float = 5.0) -> str:
    """Generate an ffmpeg concat demuxer script preserving per-frame capture timing."""
    if not records:
        raise ValueError("Cannot build ffconcat script from empty frame list")

    safe_fps = default_fps if (math.isfinite(default_fps) and default_fps > 0.0) else 5.0
    fallback_dt = 1.0 / max(0.1, safe_fps)
    lines = ["ffconcat version 1.0"]

    for i, rec in enumerate(records):
        escaped = escape_ffconcat_path(session_dir / rec.filename)
        lines.append(f"file '{escaped}'")

        if i + 1 < len(records):
            delta_ms = records[i + 1].uptime_ms - rec.uptime_ms
            duration = (delta_ms / 1000.0) if delta_ms > 0 else fallback_dt
            duration = max(0.02, min(3600.0, duration))
        else:
            duration = max(0.02, min(3600.0, fallback_dt))

        lines.append(f"duration {duration:.4f}")

    # Repeat final file entry as required by ffmpeg concat demuxer to honor the last duration.
    last_escaped = escape_ffconcat_path(session_dir / records[-1].filename)
    lines.append(f"file '{last_escaped}'")
    return "\n".join(lines) + "\n"


def _frame_sort_key(path: Path) -> Tuple[int, int, str]:
    match = _FRAME_NUM_RE.match(path.name)
    if match:
        return (0, int(match.group(1)), path.name)
    return (1, 0, path.name)


def discover_unindexed_frames(session_dir: Path) -> List[FrameRecord]:
    """Fallback scanner when manifest.csv is absent (legacy run folders)."""
    candidates = [p for p in session_dir.glob("frame_*.jpg") if p.is_file()]
    frames = sorted(candidates, key=_frame_sort_key)
    records: List[FrameRecord] = []
    for i, path in enumerate(frames):
        try:
            size_bytes = path.stat().st_size
        except OSError:
            continue
        if size_bytes <= 0:
            continue
        records.append(
            FrameRecord(
                frame_index=i,
                filename=path.name,
                uptime_ms=i * 200,
                size_bytes=size_bytes,
                width=0,
                height=0,
            )
        )
    return records


def main(argv: Sequence[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Convert an ESP32-CAM /video/run_XXXX folder to MP4 via ffmpeg.")
    parser.add_argument("session_dir", type=Path, help="Path to run_XXXX directory containing frame_*.jpg")
    parser.add_argument("-o", "--output", type=Path, default=None, help="Output MP4 path (default: <run_XXXX>.mp4)")
    parser.add_argument("--fps", type=float, default=None, help="Force constant frame rate instead of manifest timing")
    parser.add_argument("--crf", type=int, default=20, help="H.264 CRF quality (0..51, default: 20)")
    parser.add_argument("--dry-run", action="store_true", help="Print summary and target output path without encoding")
    args = parser.parse_args(argv)

    if args.fps is not None and (not math.isfinite(args.fps) or args.fps <= 0.0):
        print(f"Error: --fps must be a positive finite number, got {args.fps}", file=sys.stderr)
        return 1

    session_dir = args.session_dir.resolve()
    if not session_dir.is_dir():
        print(f"Error: session directory not found: {session_dir}", file=sys.stderr)
        return 1

    records = load_manifest(session_dir)
    used_manifest = bool(records)
    if not records:
        records = discover_unindexed_frames(session_dir)
    if not records:
        print(f"Error: no JPEG frames found in {session_dir}", file=sys.stderr)
        return 1

    default_output = session_dir.parent / f"{session_dir.name}.mp4"
    output_path = (args.output if args.output is not None else default_output).resolve()
    avg_fps = args.fps if args.fps is not None else estimate_fps(records)
    print(
        f"Session: {session_dir.name} | frames={len(records)} | "
        f"source={'manifest.csv' if used_manifest else 'glob'} | est_fps={avg_fps:.2f}"
    )

    if args.dry_run:
        print(f"Dry run complete. Output target: {output_path}")
        return 0

    ffmpeg_bin = shutil.which("ffmpeg")
    if not ffmpeg_bin:
        print("Error: ffmpeg executable not found in PATH.", file=sys.stderr)
        return 2

    output_path.parent.mkdir(parents=True, exist_ok=True)

    concat_path: Path | None = None
    try:
        if args.fps is not None:
            fixed_records = [
                FrameRecord(
                    frame_index=r.frame_index,
                    filename=r.filename,
                    uptime_ms=int(round(idx * (1000.0 / max(0.1, args.fps)))),
                    size_bytes=r.size_bytes,
                    width=r.width,
                    height=r.height,
                )
                for idx, r in enumerate(records)
            ]
            concat_content = build_ffconcat_script(session_dir, fixed_records, default_fps=args.fps)
        else:
            concat_content = build_ffconcat_script(session_dir, records, default_fps=avg_fps)

        with tempfile.NamedTemporaryFile("w", suffix=".ffconcat", encoding="utf-8", delete=False) as tmp:
            concat_path = Path(tmp.name)
            tmp.write(concat_content)

        cmd = [
            ffmpeg_bin,
            "-y",
            "-safe",
            "0",
            "-f",
            "concat",
            "-i",
            str(concat_path),
            "-vf",
            "pad=ceil(iw/2)*2:ceil(ih/2)*2",
            "-c:v",
            "libx264",
            "-pix_fmt",
            "yuv420p",
            "-crf",
            str(max(0, min(51, args.crf))),
            str(output_path),
        ]
        try:
            proc = subprocess.run(cmd, check=False)
        except OSError as exc:
            print(f"Error: failed to invoke ffmpeg: {exc}", file=sys.stderr)
            return 2

        if proc.returncode != 0:
            print(f"Error: ffmpeg exited with code {proc.returncode}", file=sys.stderr)
            return proc.returncode
    finally:
        if concat_path is not None:
            concat_path.unlink(missing_ok=True)

    print(f"Wrote MP4: {output_path}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
