#!/usr/bin/env python3
"""Frame rate of every built game in the CHGame emulator (chgame_emulator's
chg_headless), which is timed like the real chip. crisp games are paced per
frame, so one that cannot keep up with 60 fps plays in slow motion.

    python tools/fps_check.py [--emulator PATH/chg_headless] [--board rev1]

Plays each game in out/bin/<board>/ for 12 s with a few presses of A and
writes out/fps.csv, slowest first. The emulator reports about 56 fps for a
game that keeps up (its count covers the start-up too). It also keeps each
game's last frame: a game whose screen shows (next to) nothing is listed as
blank, and out/contact-<board>.png shows every game's frame, to look over.
"""
import argparse
import concurrent.futures as cf
import csv
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
OUT = ROOT / "out"
DEFAULT_EMU = [shutil.which("chg_headless") or "",
               str(ROOT.parent / "chgame_emulator" / "build" / "chg_headless.exe"),
               str(ROOT.parent / "chgame_emulator" / "build" / "chg_headless")]
PRESSES = ["a@1:0.2", "a@3:2", "a@6:0.5", "a@8:1", "a@9.5:0.3", "a@10.5:1.5"]


def fps_of(emu, binf, board):
    shot = OUT / "frames" / board / f"{binf.stem}.ppm"
    shot.parent.mkdir(parents=True, exist_ok=True)
    cmd = [emu, str(binf), "12", str(shot), "--board", board]
    for p in PRESSES:
        cmd += ["--press", p]
    try:
        p = subprocess.run(cmd, capture_output=True, text=True, timeout=120)
    except subprocess.TimeoutExpired:
        return None
    m = re.search(r"game ([0-9.]+) fps", p.stdout)
    return float(m.group(1)) if m else None


def frame_info(board, gid):
    """(colours on the panel, share of the panel not in its most common
    colour) for the game's last frame, or None."""
    from PIL import Image
    f = OUT / "frames" / board / f"{gid}.ppm"
    if not f.exists():
        return None
    img = Image.open(f).convert("RGB")
    counts = img.getcolors(1 << 16) or []
    if not counts:
        return None
    total = sum(n for n, _ in counts)
    return len(counts), 1 - max(n for n, _ in counts) / total


def contact_sheet(board, ids):
    from PIL import Image
    cols = 16
    rows = (len(ids) + cols - 1) // cols
    sheet = Image.new("RGB", (cols * 130, rows * 130), (40, 40, 40))
    for i, gid in enumerate(ids):
        f = OUT / "frames" / board / f"{gid}.ppm"
        if f.exists():
            sheet.paste(Image.open(f).convert("RGB"), ((i % cols) * 130 + 1, (i // cols) * 130 + 1))
    out = OUT / f"contact-{board}.png"
    sheet.save(out, optimize=True)
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--emulator")
    ap.add_argument("--board", default="rev1")
    ap.add_argument("--jobs", type=int, default=os.cpu_count() or 4)
    ap.add_argument("--out", help="the build's output folder (default out/)")
    a = ap.parse_args()
    global OUT
    if a.out:
        OUT = Path(a.out).resolve()
    emu = a.emulator or next((e for e in DEFAULT_EMU if e and Path(e).exists()), None)
    if not emu:
        sys.exit("chg_headless not found: pass --emulator")
    plans = {}
    if (OUT / "report.csv").exists():
        with open(OUT / "report.csv", newline="", encoding="utf-8") as f:
            plans = {r["id"]: r["ram_tier"] for r in csv.DictReader(f)
                     if r["board"] == a.board and r["status"] == "ok"}
    # a build still running: its log is newer than the report
    log = OUT / "build_all.log"
    if log.exists() and (not (OUT / "report.csv").exists()
                         or log.stat().st_mtime > (OUT / "report.csv").stat().st_mtime):
        plans = {}
        for line in log.read_text(encoding="utf-8", errors="replace").splitlines():
            m = re.match(r"\[\s*\d+/\d+\] ok\s+(\S+)\s+(\S+).*tier (\S+)", line)
            if m and m.group(1) == a.board:
                plans[m.group(2)] = m.group(3)
    # only the games the last build made (out/bin may hold older ones)
    bins = sorted(b for b in (OUT / "bin" / a.board).glob("*.bin")
                  if not plans or b.stem in plans)
    with cf.ThreadPoolExecutor(max_workers=a.jobs) as ex:
        fps = list(ex.map(lambda b: fps_of(emu, b, a.board), bins))
    rows = sorted(((b.stem, f) for b, f in zip(bins, fps)), key=lambda r: (r[1] or 0))
    info = {gid: frame_info(a.board, gid) for gid, _ in rows}
    blank = [gid for gid, inf in info.items()
             if inf is None or inf[0] < 2 or inf[1] < 0.003]
    with open(OUT / f"fps-{a.board}.csv", "w", newline="", encoding="utf-8") as f:
        w = csv.writer(f)
        w.writerow(["id", "fps", "ram_plan", "colours", "drawn", "blank"])
        for gid, v in rows:
            inf = info.get(gid) or (0, 0)
            w.writerow([gid, v if v is not None else "", plans.get(gid, ""), inf[0],
                        round(inf[1], 3), int(gid in blank)])
    sheet = contact_sheet(a.board, sorted(gid for gid, _ in rows))
    print(f"Screens: {len(rows) - len(blank)} show something, {len(blank)} blank"
          + (f": {', '.join(blank)}" if blank else "") + f". {sheet}")
    got = [v for _, v in rows if v is not None]
    slow = [(g, v) for g, v in rows if v is not None and v < 50]
    print(f"{len(got)} games: {sum(v >= 54 for v in got)} keep up (54+ fps), "
          f"{len(slow)} under 50 fps. out/fps-{a.board}.csv")
    for g, v in slow[:30]:
        print(f"  {v:5.1f}  {g}  ({plans.get(g, '')})")


if __name__ == "__main__":
    main()
