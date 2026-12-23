#!/usr/bin/env python3
"""Summarize audio_voice events from one or more Givoice debug.log files.

Usage: scripts/analyze_voice_log.py debug.log [more.log ...]
The events hold loudness and timing only, never audio or text.
"""
import re
import statistics
import sys
from datetime import datetime


def percentiles(values):
    ordered = sorted(values)
    pick = lambda q: ordered[round(q * (len(ordered) - 1))]
    return f"p10 {pick(.1):.2f} / median {statistics.median(ordered):.2f} / p90 {pick(.9):.2f}"


def main(paths):
    rows = []
    for path in paths:
        for line in open(path, encoding="utf-8", errors="replace"):
            match = re.match(r"(\d+) .*?audio_voice (v=[12] .*)", line)
            if match:
                row = dict(item.split("=", 1) for item in match[2].split() if "=" in item)
                row.update(at=int(match[1]) / 1000, path=path)
                rows.append(row)
    if not rows:
        raise SystemExit("No audio_voice events; the log is from an older version or has no recordings.")
    total = lambda key: sum(int(row[key]) for row in rows) / 1000
    split = [row for row in rows if row["split"] == "1"]
    compared = [row for row in rows if "separation" in row]
    print(f"recordings {len(rows)} from {len(paths)} log(s)")
    print(f"recorded {total('duration_ms'):.0f}s, voice {total('voice_ms'):.0f}s, "
          f"sent {total('sent_ms'):.0f}s, quieter voice removed {total('removed_voice_ms'):.0f}s")
    print(f"split into two voices: {len(split)} ({100 * len(split) / len(rows):.0f}%)")
    for key in ("difference_db", "separation", "main_db", "other_db"):
        if compared:
            print(f"{key:14} {percentiles([float(row[key]) for row in compared])}")
    near = [row for row in compared if row["split"] == "0"
            and float(row["separation"]) >= 4 and float(row["difference_db"]) >= 1]
    print(f"near misses (separation >= 4, difference >= 1 dB, not split): {len(near)}")
    print("\nmost voice removed:")
    for row in sorted(split, key=lambda row: -int(row["removed_voice_ms"]))[:10]:
        print(f"  {datetime.fromtimestamp(row['at']):%m-%d %H:%M:%S} voice {int(row['voice_ms']) / 1000:.1f}s "
              f"removed {int(row['removed_voice_ms']) / 1000:.1f}s difference {row['difference_db']} dB "
              f"separation {row['separation']}  {row['path']}")


if __name__ == "__main__":
    if len(sys.argv) < 2:
        raise SystemExit(__doc__)
    main(sys.argv[1:])
