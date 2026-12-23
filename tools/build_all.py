#!/usr/bin/env python3
"""Build every crisp game for CHGame and pack them into one .chgame cart.

Each game in games/ becomes its own binary (one game per binary: the CHGame
has 50 KB of flash and 18 KB of RAM for a sketch), built in parallel for
each board, and the cart lists them all in the SD game menu, in folders.

    python tools/build_all.py                 # all games, rev0 + rev1, cart
    python tools/build_all.py --games PinClimb,BCannon --boards rev1
    python tools/build_all.py --jobs 8 --no-cart

Output (out/):
    bin/<board>/<id>.bin   the binaries
    logs/<board>/<id>.txt  each build's compiler output
    report.csv             flash, RAM and status of every build
    crisp-games.chgame     the cart with every game (only games that built
                           for a board get that board's binary; a game with
                           none is left out)
    carts/<id>.chgame      each game on a cart of its own
    crisp-game-lib-chgame.zip  the release: crisp-games.chgame, the carts in
                           carts/, and an SD card's
                           files per board (sdcard-<board>/: GAMES/ with a
                           CRISP GAME LIB menu folder); needs tools/ of a
                           bateske/CHGame checkout (--chgame-tools)
    shots/<id>.png         pictures made in this run, also copied to
                           screenshots/<id>.png (kept in the repository; a
                           build uses those, --refresh-shots makes them again)

The game sources are used as they are: each is copied, alone, into a staged
copy of the sketch (cglpchgame/), with a gameSelect.h naming its add function
and a framebuffer sized to its view (-DGFX_W/-DGFX_H).
"""
import argparse
import concurrent.futures as cf
import csv
import json
import math
import os
import re
import shutil
import subprocess
import sys
import threading
import time
import zipfile
import queue
import zlib
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SKETCH = ROOT / "cglpchgame"
GAMES = ROOT / "games"
OUT = ROOT / "out"
# The cart pictures, kept in the repository so that a build (CI) needs
# neither the other ports' screenshots nor a host compiler.
SHOTS = ROOT / "screenshots"
# Games that do not fit (one id a line, then # and why): not built, not on
# any cart. --write-excluded adds this run's failures.
EXCLUDED = ROOT / "excluded_games.txt"
# Games built with -O2 (and LTO) instead of the board's -Os, where that fits
# and is measurably faster: {"id": "O2"} (tools/build_all.py --opt O2 --out
# DIR builds the experiment beside the real build).
GAME_OPTS = ROOT / "game_opts.json"
WRITE_STATE = True   # False with --out: the repository's files are only read
PANEL = 128
REPO_URL = "https://github.com/joyrider3774/crisp-game-lib-portable-chgame"
# Title -> the original game's page (from crisp-game-lib-portable-sdl).
SDL_PORT_CSV = ROOT / "data" / "ported_games.csv"
DEFAULT_GCC = [shutil.which("gcc") or "", r"C:\msys64\ucrt64\bin\gcc.exe"]

DEFAULT_CLI = [
    r"C:\arduino2\resources\app\lib\backend\resources\arduino-cli.exe",
    shutil.which("arduino-cli") or "",
]


# ------------------------------------------------------------------ games

def scan_game(path):
    src = path.read_text(encoding="utf-8", errors="replace")
    m = re.search(r'char\s*\*\s*title\s*=\s*"([^"]*)"', src)
    title = m.group(1).strip() if m else ""
    m = re.search(r"void\s+(addGame\w*)\s*\(\s*(?:void)?\s*\)\s*\{", src)
    if not m:
        raise ValueError(f"{path.name}: no addGame function")
    func = m.group(1)
    m = re.search(r"addGame\s*\((.*?)\)\s*;", src[m.end():], re.S)
    args = [a.strip() for a in m.group(1).split(",")] if m else []
    uses_mouse = len(args) >= 7 and args[5] not in ("false", "0")
    vx = re.search(r"\.viewSizeX\s*=\s*(\d+)", src)
    vy = re.search(r"\.viewSizeY\s*=\s*(\d+)", src)
    dark = re.search(r"\.isDarkColor\s*=\s*(true|1)\b", src) is not None
    vx = int(vx.group(1)) if vx else 100
    vy = int(vy.group(1)) if vy else 100
    m = re.search(r'char\s*\*\s*description\s*=\s*((?:"(?:[^"\\]|\\.)*"\s*)+);', src)
    description = ""
    if m:
        parts = re.findall(r'"((?:[^"\\]|\\.)*)"', m.group(1))
        description = "".join(parts).encode().decode("unicode_escape")
    stem = path.stem[4:] if path.stem.startswith("game") else path.stem
    gid = re.sub(r"[^a-z0-9]", "", stem.lower())[:32] or "game"
    return {
        "file": path,
        "stem": stem,
        "id": gid,
        "func": func,
        "title": title or stem,
        "viewX": vx,
        "viewY": vy,
        "usesMouse": uses_mouse,
        "description": description,
        "dark": dark,
    }


# crisp's control words -> the CHGame's buttons.
CONTROL_WORDS = {
    "tap": "A / B: tap", "hold": "A / B: hold", "release": "A / B: release",
    "press": "A / B: press", "slide": "D-pad", "mouse": "D-pad",
    "arrow": "D-pad", "arrows": "D-pad", "left": "D-pad left",
    "right": "D-pad right", "up": "D-pad up", "down": "D-pad down",
    "a": "A", "b": "B",
}


def controls(game):
    """The game's own description lines, such as "[Tap] Jump", as cart
    buttons; then the CHGame's own."""
    out = []
    lines = game["description"].splitlines()
    for i, line in enumerate(lines):
        m = re.match(r"\s*\[([^\]]+)\]\s*(.*)", line)
        if not m:
            continue
        action = m.group(2).strip()
        if not action and i + 1 < len(lines) and "[" not in lines[i + 1]:
            action = lines[i + 1].strip()  # "[Hold]\n Adjust power"
        if not action:
            continue
        key = m.group(1).strip()
        word = key.lower()
        control = CONTROL_WORDS.get(word)
        if control is None:
            parts = [CONTROL_WORDS.get(w.strip(), w.strip())
                     for w in re.split(r"[/+,]| or ", word) if w.strip()]
            control = " / ".join(parts) if parts else key
        if game["usesMouse"] and control.startswith("A / B"):
            control = control.replace("A / B", "A")
        out.append({"control": control, "action": action})
    if game["usesMouse"]:
        out.insert(0, {"control": "D-pad", "action": "Move the cursor"})
    if not out:
        out.append({"control": "A / B", "action": "Play"})
    out += [{"control": "SELECT", "action": "Sound on/off"},
            {"control": "START", "action": "Back to the game menu"}]
    return out


def original_urls():
    """Title -> the original game's page, from the SDL port's list."""
    urls = {}
    try:
        with open(SDL_PORT_CSV, newline="", encoding="utf-8") as f:
            for row in csv.DictReader(f):
                urls[row["Title"].strip().upper()] = row["URL"].strip()
    except OSError:
        pass
    return urls


def info_text(game, url):
    lines = [l.strip() for l in game["description"].splitlines() if l.strip()]
    text = f"{game['title']}: a crisp-game-lib game by ABA Games."
    if lines:
        text += " " + " ".join(lines)
        if text[-1] not in ".!?":
            text += "."
    if url:
        text += f" Play the original: {url}"
    return text


def framebuffer_size(vx, vy, view_max=PANEL):
    """The smallest framebuffer CHGfx accepts that holds the view as the
    platform layer draws it (1:1, or shrunk to fit view_max x view_max)."""
    s = min(view_max / vx, view_max / vy, 1.0)
    pw, ph = int(vx * s), int(vy * s)
    w = min(PANEL, (pw + 7) // 8 * 8)  # W: a multiple of 8
    h = ph
    while h < PANEL and (w * h // 2) % 32:  # W*H/2: a multiple of 32
        h += 1
    return w, h


def save_ids(games):
    """A stable 16-bit number per game for its save records' magic: from
    its id, so it does not change when games are added."""
    used = set()
    for g in sorted(games, key=lambda g: g["id"]):
        n = zlib.crc32(g["id"].encode()) & 0xFFFF
        while n in used:
            n = (n + 1) & 0xFFFF
        used.add(n)
        g["saveId"] = n


def assign_folders(games):
    """A menu folder per first letter: "A", "B" ... (anything else: "#")."""
    games.sort(key=lambda g: (g["title"].upper(), g["id"]))
    for g in games:
        c = g["title"][:1].upper()
        g["folder"] = c if "A" <= c <= "Z" else "#"


# ------------------------------------------------------------------ covers

def font_bits():
    """The crisp font (cglpchgame/src/textPattern.c): char -> 6 row bytes."""
    src = (SKETCH / "src" / "textPattern.c").read_text(encoding="utf-8")
    rows = re.findall(r"\{(0x[0-9a-f]{2}(?:, 0x[0-9a-f]{2}){5})\}", src)
    return {chr(33 + i): [int(v, 16) for v in r.split(", ")]
            for i, r in enumerate(rows)}


def draw_text(img, font, text, x, y, scale, colour):
    for i, ch in enumerate(text):
        bits = font.get(ch)
        if not bits:
            continue
        for gy, row in enumerate(bits):
            for gx in range(6):
                if row >> gx & 1:
                    x0 = x + (i * 6 + gx) * scale
                    y0 = y + gy * scale
                    img.paste(colour, (x0, y0, x0 + scale, y0 + scale))


def text_width(text, scale):
    return len(text) * 6 * scale


# crisp's colours (cglp.c getRgb), for the covers.
CRISP_COLOURS = [(0xE9, 0x1E, 0x63), (0x4C, 0xAF, 0x50), (0xFF, 0xC1, 0x07),
                 (0x3F, 0x51, 0xB5), (0x9C, 0x27, 0xB0), (0x03, 0xA9, 0xF4)]
CREAM, GREY, BLACK = (0xFF, 0xF4, 0xD6), (0x80, 0x80, 0x80), (0, 0, 0)


def cover(path, big, top, bottom, colour, sub=""):
    """A 128x128 cover: big lettering in the crisp font over its shadow, a
    line above and one below. Colours: the menu's free ones and `colour`."""
    from PIL import Image
    img = Image.new("RGB", (PANEL, PANEL), CREAM)
    font = font_bits()
    scale = max(1, min(14, (PANEL - 8) // (6 * len(big))))
    w = text_width(big, scale)
    x = (PANEL - w) // 2 - scale // 2  # the glyphs carry a blank column
    y = (PANEL - 6 * scale) // 2 - scale // 2
    if sub:
        y -= 8
    draw_text(img, font, big, x + max(1, scale // 4), y + max(1, scale // 4),
              scale, GREY)
    draw_text(img, font, big, x, y, scale, colour)
    if sub:
        draw_text(img, font, sub, (PANEL - text_width(sub, 2)) // 2,
                  y + 6 * scale + 4, 2, BLACK)
    for text, ty in ((top, 4), (bottom, PANEL - 11)):
        draw_text(img, font, text, (PANEL - text_width(text, 1)) // 2, ty, 1, BLACK)
    path.parent.mkdir(parents=True, exist_ok=True)
    img.save(path, optimize=True)
    return path


def make_covers(games):
    """A cover for each folder and one for the cart."""
    counts = {}
    for g in games:
        counts[g["folder"]] = counts.get(g["folder"], 0) + 1
    covers = {}
    for i, (name, n) in enumerate(sorted(counts.items())):
        covers[name] = cover(OUT / "covers" / f"folder-{name.replace('#', 'other')}.png",
                             name, "CRISP GAME LIB", f"{n} GAME{'S' if n > 1 else ''}",
                             CRISP_COLOURS[i % len(CRISP_COLOURS)])
    covers[""] = cover(OUT / "covers" / "cart.png", "CRISP", "ABA GAMES",
                       f"{len(games)} GAMES", CRISP_COLOURS[0], sub="GAME LIB")
    return covers


# ------------------------------------------------------------------ build

def sync_file(src_bytes, dst):
    """Writes dst only when it changes, so arduino-cli's incremental build
    keeps the objects of what did not."""
    if dst.exists() and dst.read_bytes() == src_bytes:
        return
    dst.write_bytes(src_bytes)


def stage(game, tier_defines, slot):
    """The worker slot's sketch folder, made to hold this game: the sketch,
    the library, the game's source, gameSelect.h and buildConfig.h. One
    folder per slot, kept between builds, so the core and the libraries are
    compiled once per slot and board, not once per game."""
    d = OUT / "stage" / f"slot{slot}" / "cglpchgame"
    (d / "src").mkdir(parents=True, exist_ok=True)
    want = {"cglpchgame.ino": (SKETCH / "cglpchgame.ino").read_bytes()}
    srcs = {}
    for f in (SKETCH / "src").iterdir():
        # The library, but not the game the sketch folder holds for the IDE.
        if f.is_file() and (not f.name.startswith("game") or f.name == "gameSelect.c") \
                and f.name != "buildConfig.h":
            srcs[f.name] = f.read_bytes()
    srcs[game["file"].name] = game["file"].read_bytes()
    srcs["gameSelect.h"] = (f"// Written by tools/build_all.py\n"
                            f"#define CGLP_ADD_GAME {game['func']}\n"
                            f"#define CGLP_GAME_ID {game['saveId']}\n").encode()
    srcs["buildConfig.h"] = ("// Written by tools/build_all.py: this build's limits\n"
                             + "".join(f"#define {k} {v}\n" for k, v in tier_defines)
                             ).encode()
    for name in list((d / "src").iterdir()):
        if name.name not in srcs:
            name.unlink()  # the last game's source
    for name, data in srcs.items():
        sync_file(data, d / "src" / name)
    sync_file(want["cglpchgame.ino"], d / "cglpchgame.ino")
    return d


# A game whose own data does not leave room for the library's defaults is
# built again with smaller limits (cglp.c, particle.c, sound.c; written to
# the staged src/buildConfig.h), from the least felt to the most:
#   1. a smaller character cache (a little speed), fewer particles (sparks),
#      a shorter title-screen replay;
#   2. fewer hit boxes, but never fewer than 1.5x the most the game was
#      measured to use (hitbox_peaks.json), so no collision is lost;
#   3. a smaller sound step pool and the smallest cache, particles, replay;
#   4. the character drawing in flash instead of SRAM (slower text);
#   5. the library's core in flash too: soft float, collisions, floors
#      (10-20 % slower);
#   6. the view drawn smaller, in a smaller framebuffer.
# A build that overflows goes straight to the first plan that saves enough.
HB_DEFAULT = 256          # MAX_HIT_BOX_COUNT in cglp.c
HB_BYTES = 12             # one hit box
CUTS_1 = [("MAX_CACHED_CHARACTER_PATTERN_COUNT", 24), ("MAX_PARTICLE_COUNT", 16),
          ("MAX_RECORDED_INPUT_RUNS", 32)]
CUTS_1_SAVES = 16 * 28 + 16 * 24 + 96 * 2
CUTS_3 = [("MAX_CACHED_CHARACTER_PATTERN_COUNT", 12), ("MAX_PARTICLE_COUNT", 8),
          ("MAX_RECORDED_INPUT_RUNS", 16), ("SOUND_STEP_POOL", 120)]
CUTS_3_SAVES = 28 * 28 + 24 * 24 + 112 * 2 + 80 * 3
HB_STEPS = [192, 160, 128, 96, 80, 64, 48, 32]
FLASH_DRAW = [("CGLP_FLASH_DRAW", 1)]
FLASH_DRAW_SAVES = 430          # measured: md_drawCharacter
FLASH_CODE = [("CGLP_FLASH_CODE", 1)]
FLASH_CODE_SAVES = 2050         # ... and the soft float, collisions, floors
# A game that needs more hit boxes than this is not built: it would not fit,
# and with fewer it would lose collisions (excluded_games.txt).
HB_MAX = 600


def ceil16(n):
    return -(-int(n) // 16) * 16


def hitbox_base(game):
    """The hit boxes a game starts with: the library's 256, or 1.1x its
    measured peak when it uses more than 256."""
    peak = game.get("hitboxPeak")
    return HB_DEFAULT if not peak or peak <= HB_DEFAULT else ceil16(peak * 1.1)
VIEW_MAXES = [112, 100, 96, 88, 80, 72, 64]
# A game is not put on the CHGame if it would be drawn smaller than this
# (its 6x6 characters lose too many pixels): one whose view is too big for the
# screen, and no RAM plan shrinks a view below it either.
MIN_SCALE = 0.73


def view_scale(game, view_max=PANEL):
    return min(view_max / game["viewX"], view_max / game["viewY"], 1.0)
# Games measured to draw this many hit boxes or more get the collision grid
# (cglp.c, CGLP_HIT_GRID): fewer tests a frame, for (MAX_HIT_BOX_COUNT / 32)
# * 48 bytes of RAM.
HB_GRID_MIN = 96


def hitbox_floor(game):
    """The fewest hit boxes the game may be given: 1.5x its measured peak
    (at least 32), or 64 when it was not measured."""
    peak = game.get("hitboxPeak")
    if peak is None:
        return 64
    return max(32, -(-int(peak * 1.5) // 16) * 16)


def ram_plans(game):
    """The game's builds, most generous first: (name, defines, framebuffer,
    bytes saved against the first)."""
    fb_bytes = lambda wh: wh[0] * wh[1] // 2
    fb0 = game["fb"]
    floor = hitbox_floor(game)
    base = hitbox_base(game)
    hb0 = [] if base == HB_DEFAULT else [("MAX_HIT_BOX_COUNT", base)]
    extra = (HB_DEFAULT - base) * HB_BYTES  # negative: more than the default
    tag = "" if base == HB_DEFAULT else f"+hb{base}"
    plans = [("defaults" + tag, hb0, fb0, extra),
             ("cuts1" + tag, CUTS_1 + hb0, fb0, CUTS_1_SAVES + extra)]
    for hb in HB_STEPS:
        if floor <= hb < base:
            plans.append((f"cuts1+hb{hb}", CUTS_1 + [("MAX_HIT_BOX_COUNT", hb)], fb0,
                          CUTS_1_SAVES + (HB_DEFAULT - hb) * HB_BYTES))
    hb = min(floor, base)
    hbd = [("MAX_HIT_BOX_COUNT", hb)]
    hb_saves = (HB_DEFAULT - hb) * HB_BYTES
    plans.append((f"cuts3+hb{hb}", CUTS_3 + hbd, fb0, CUTS_3_SAVES + hb_saves))
    plans.append((f"cuts3+hb{hb}+flashdraw", CUTS_3 + hbd + FLASH_DRAW, fb0,
                  CUTS_3_SAVES + hb_saves + FLASH_DRAW_SAVES))
    last = CUTS_3 + hbd + FLASH_CODE
    last_saves = CUTS_3_SAVES + hb_saves + FLASH_CODE_SAVES
    plans.append((f"cuts3+hb{hb}+flashcode", last, fb0, last_saves))
    for vm in VIEW_MAXES:
        if view_scale(game, vm) < MIN_SCALE:
            break
        fb = framebuffer_size(game["viewX"], game["viewY"], vm)
        if fb_bytes(fb) < fb_bytes(fb0) and fb != plans[-1][2]:
            plans.append((f"cuts3+hb{hb}+flashcode+view{vm}", last + [("CGLP_VIEW_MAX", vm)],
                          fb, last_saves + fb_bytes(fb0) - fb_bytes(fb)))
    if (game.get("hitboxPeak") or 0) >= HB_GRID_MIN:
        plans = [(n + "+grid", d + [("CGLP_HIT_GRID", 1)], f, sv) for n, d, f, sv in plans]
    return plans


RAM_OVERFLOW_RE = re.compile(r"overlaps section \.bss|region `RAM' overflowed|"
                             r"will not fit in region `RAM'|data section exceeds")
BSS_END_RE = re.compile(r"section \.stack VMA \[([0-9a-f]+),[0-9a-f]+\] overlaps "
                        r"section \.bss VMA \[[0-9a-f]+,([0-9a-f]+)\]")
OVERFLOW_BY_RE = re.compile(r"overflowed by (\d+) bytes")


def ram_overflow(log):
    """How many bytes too big the RAM is, from the linker's message."""
    m = BSS_END_RE.search(log)
    if m:
        return int(m.group(2), 16) + 1 - int(m.group(1), 16)
    m = OVERFLOW_BY_RE.search(log)
    return int(m.group(1)) if m else 0


# The board's compiler flags (platform.txt) without -msave-restore: that
# makes every function's prologue and epilogue a call to shared code in
# flash, which saves a little flash and costs 10-50 % of the frame rate in
# call-heavy games. (Set here, not in build.extra_flags, so the LTO link's
# code generation gets it too.)
# -fno-inline-functions-called-once: with LTO, a game's helpers called once
# are inlined into its update(), and each brings its own 269-byte Collision
# temporaries into one stack frame: 4 KB and more, past the 2 KB stack into the
# statics. Same speed, a little less flash.
COMPILER_FLAGS = ("compiler.extra_flags=-march={build.march} -mabi={build.mabi} "
                  "-msmall-data-limit=8 -fmessage-length=0 -fsigned-char "
                  "-ffunction-sections -fdata-sections -fno-common "
                  "-fno-inline-functions-called-once")

_slot = threading.local()
_peak_lock = threading.Lock()
_free_slots = queue.Queue()


def in_slot(fn):
    """Runs fn(...) holding one of the worker slots (its own sketch folder,
    build folder and core cache)."""
    def run(*args):
        n = _free_slots.get()
        _slot.n = n
        try:
            return fn(*args)
        finally:
            _free_slots.put(n)
    return run


SIZE_RE = re.compile(r"Sketch uses (\d+) bytes")
RAM_RE = re.compile(r"Global variables use (\d+) bytes")


# The stack. The board reserves 2 KB for it at the top of RAM; a game that
# needs more uses the free RAM below it (the gap between the statics and the
# reserved stack), and past that it overwrites the statics. Every build paints
# its free RAM at power-on (cglpchgame.ino); played in the emulator, the
# deepest word written is the stack it needed. A build must leave a gap of
# (stack + STACK_MARGIN - 2 KB). The peaks are kept in stack_peaks.json, so a
# build without the emulator (CI) checks against them.
RAM_MAX = 18416            # statics, both boards (the board package's limit)
STACK_RESERVED = 2048
STACK_MARGIN = 384         # interrupts at the worst moment, paths not played
STACK_PEAKS = ROOT / "stack_peaks.json"
DEFAULT_EMU = [shutil.which("chg_headless") or "",
               str(ROOT.parent / "chgame_emulator" / "build" / "chg_headless.exe"),
               str(ROOT.parent / "chgame_emulator" / "build" / "chg_headless")]
STACK_MARK = 0xA5C3E1F7
STACK_REACHED = -1         # measure_stack(): the stack reached the statics
EMULATOR = None            # set by main()


def ebss_of(mapf, ram):
    """Where the statics end: _ebss from the build's linker map (the RAM
    size alone misses the sections' alignment)."""
    try:
        m = re.search(r"0x([0-9a-f]+)\s+PROVIDE \(_ebss = \.\)",
                      Path(mapf).read_text(encoding="utf-8", errors="replace"))
        if m:
            return int(m.group(1), 16)
    except OSError:
        pass
    return (0x20000010 + int(ram) + 3) & ~3


# The play that measures the stack: 60 s of A taps, holds and quick repeats
# (12 s and 30 s missed the deepest paths of some games).
STACK_SECONDS = 60


def _stack_presses():
    out, t, i = [], 1.0, 0
    pattern = [(0.2, 2.0), (2.0, 1.0), (0.5, 1.5), (1.0, 0.5), (0.3, 0.7), (1.5, 1.0),
               (0.1, 0.3), (0.1, 0.6)]
    while t < STACK_SECONDS - 0.5:
        dur, gap = pattern[i % len(pattern)]
        out += ["--press", f"a@{t:.2f}:{dur}"]
        t += dur + gap
        i += 1
    return out


STACK_PRESSES = _stack_presses()


def measure_stack(binf, board, ram, mapf=None):
    """Plays a build in the emulator for STACK_SECONDS and returns the most stack it
    used (bytes), STACK_REACHED, or None."""
    if not EMULATOR:
        return None
    ebss = ebss_of(mapf, ram) if mapf else (0x20000010 + int(ram) + 3) & ~3
    n = (0x20005000 - ebss) // 4
    cmd = [EMULATOR, str(binf), str(STACK_SECONDS), os.devnull, "--board", board,
           "--no-bootloader", *STACK_PRESSES, "--mem", "%08x" % ebss, str(n)]
    try:
        p = subprocess.run(cmd, capture_output=True, text=True, timeout=120)
    except subprocess.TimeoutExpired:
        return None
    words = [(int(l.split()[1], 16), int(l.split()[2])) for l in p.stdout.splitlines()
             if l.startswith("mem ")]
    # The deepest write: the lowest word that lost its marker. (A big stack
    # frame can be written only here and there, so a run of intact markers
    # above the deepest write does not mean the stack ends there.) If the
    # very first word lost it, the stack reached the statics: then it is
    # reported as reaching past them, so the build is short.
    words = [(a, v) for a, v in words if a < 0x20005000]
    low = next((a for a, v in words if v != STACK_MARK), None)
    if low is None:
        return None
    if low <= ebss + 4:
        return STACK_REACHED  # how deep it would have gone is not known
    return 0x20005000 - low


def stack_short(game, ram, measured):
    """Bytes the build is short for the game's stack (0: it fits)."""
    stack = max(game.get("stackPeak") or 0, measured or 0)
    if not stack:
        return 0
    gap = RAM_MAX - int(ram)
    return max(0, stack + STACK_MARGIN - STACK_RESERVED - gap)


# The plan each game built with, per board, kept in the repository: the next
# build starts there (the same binaries, no failed attempts first).
BUILD_PLANS = ROOT / "build_plans.json"


def read_build_plans():
    if BUILD_PLANS.exists():
        return json.loads(BUILD_PLANS.read_text(encoding="utf-8"))
    return {}


def save_build_plans(results):
    plans = read_build_plans()
    for r in results:
        if r["status"] == "ok" and r.get("tier") not in (None, "", "-"):
            plans.setdefault(r["id"], {})[r["board"]] = r["tier"]
    BUILD_PLANS.write_text(json.dumps(dict(sorted(plans.items())), indent=1) + "\n",
                           encoding="utf-8")


def build(cli, game, board, extra_flags):
    peak = game.get("hitboxPeak")
    if peak and peak > HB_MAX:
        return {"id": game["id"], "board": board, "seconds": 0, "flash": "", "ram": "",
                "status": "failed", "tier": "-", "hbLimit": "",
                "error": f"needs {peak} hit boxes (at most {HB_MAX} can fit)"}
    if view_scale(game) < MIN_SCALE:
        return {"id": game["id"], "board": board, "seconds": 0, "flash": "", "ram": "",
                "status": "failed", "tier": "-", "hbLimit": "",
                "error": f"drawn at {view_scale(game) * 100:.0f}% (under {MIN_SCALE * 100:.0f}%): "
                         f"its {game['viewX']}x{game['viewY']} view is too big for the screen"}
    plans = ram_plans(game)
    names = [p[0] for p in plans]
    remembered = game.get("plans", {}).get(board)
    k = names.index(remembered) if remembered in names else 0
    while True:
        name, defines, fb, saves = plans[k]
        g = dict(game, fb=fb)
        res, log = build_once(cli, g, board, extra_flags, defines)
        if res["status"] != "ok" and not re.search(r"error:|overflow|will not fit", log):
            # Failed with no compiler message (a tool crashed?): once more.
            res, log = build_once(cli, g, board, extra_flags, defines)
        res["tier"] = name
        res["fbUsed"] = f"{fb[0]}x{fb[1]}"
        res["hbLimit"] = dict(defines).get("MAX_HIT_BOX_COUNT", HB_DEFAULT)
        short = 0
        if res["status"] == "ok":
            st = measure_stack(OUT / "bin" / board / f"{game['id']}.bin", board, res["ram"],
                               res.get("map"))
            if st == STACK_REACHED:
                # it overran into the statics: not known by how much, so ask
                # for a step more room (the next plans save more)
                res["stack"] = "overran"
                short = STACK_MARGIN + 256
            else:
                if st is not None:
                    res["stack"] = st
                    with _peak_lock:
                        game["stackPeak"] = max(game.get("stackPeak") or 0, st)
                short = stack_short(game, res["ram"], st)
            if not short:
                return res
            res["status"] = "failed"
            res["error"] = f"stack: {short} B short"
            over = short
        elif not RAM_OVERFLOW_RE.search(log):
            return res
        else:
            over = ram_overflow(log)
        need = saves + over + 64
        nxt = next((n for n in range(k + 1, len(plans)) if plans[n][3] >= need), None)
        if nxt is None:
            if not short:
                res["error"] = f"RAM overflow by {over} B at the smallest plan" \
                    if k == len(plans) - 1 else f"RAM: needs {need - saves} B more than any plan saves"
            return res
        k = nxt


def opt_props(game):
    if game.get("opt") == "O2":
        return ["--build-property", "build.flags.optimize=-O2 -flto"]
    return []


def build_once(cli, game, board, extra_flags, tier_defines):
    slot = getattr(_slot, "n", 0)
    sketch = stage(game, tier_defines, slot)
    bpath = OUT / "build" / f"slot{slot}-{board}"
    w, h = game["fb"]
    # GFX_CHUNK_ROWS=1 halves CHGfx's DMA buffers (512 B) for a flush under
    # 1 % slower.
    flags = f"-DGFX_W={w} -DGFX_H={h} -DGFX_CHUNK_ROWS=1"
    if extra_flags:
        flags += " " + extra_flags
    # One compile at a time inside a build (the script runs the builds side
    # by side), and a core cache per worker slot: builds racing on one
    # shared cached core block each other on Windows.
    env = dict(os.environ, ARDUINO_BUILD_CACHE_PATH=str(OUT / "cache" / f"slot{slot}"))
    cmd = [cli, "compile", "-j", "1",
           "--build-property", COMPILER_FLAGS] + opt_props(game) + [
           "-b", f"CHGame:ch32v:{board}:usb=uploadonly",
           "--build-property", "compiler.c.extra_flags=-fsingle-precision-constant",
           "--build-property", f"build.extra_flags={flags}",
           "--build-path", str(bpath), str(sketch)]
    binf = bpath / "cglpchgame.ino.bin"
    if binf.exists():
        binf.unlink()  # the slot's last game
    t0 = time.time()
    p = subprocess.run(cmd, capture_output=True, text=True, errors="replace", env=env)
    log = p.stdout + p.stderr
    logf = OUT / "logs" / board / f"{game['id']}.txt"
    logf.parent.mkdir(parents=True, exist_ok=True)
    logf.write_text(" ".join(cmd) + "\n\n" + log, encoding="utf-8")
    res = {"id": game["id"], "board": board, "seconds": round(time.time() - t0, 1),
           "flash": "", "ram": "", "status": "ok", "error": ""}
    m = SIZE_RE.search(log)
    if m:
        res["flash"] = int(m.group(1))
    m = RAM_RE.search(log)
    if m:
        res["ram"] = int(m.group(1))
    binf = bpath / "cglpchgame.ino.bin"
    if p.returncode != 0 or not binf.exists():
        res["status"] = "failed"
        if RAM_OVERFLOW_RE.search(log):
            res["error"] = "RAM overflow"
            return res, log
        errs = [l for l in log.splitlines()
                if re.search(r"error:|overflowed|will not fit", l)]
        res["error"] = (errs[0] if errs else log.strip().splitlines()[-1:] or ["?"])[0][:300]
    else:
        dst = OUT / "bin" / board / f"{game['id']}.bin"
        dst.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(binf, dst)
        res["map"] = str(bpath / "cglpchgame.ino.map")
    return res, log


# ------------------------------------------------------------------ screenshots

# Colours a picture may use besides its own 11 (spec/chgame.md, Pictures).
FREE_COLOURS = {(0xFF, 0xF4, 0xD6), (0x80, 0x80, 0x80), (0, 0, 0),
                (0xD6, 0x20, 0x20), (0xFF, 0x00, 0xFF)}
MAX_COLOURS = 11


def reduce_colours(img):
    """At most MAX_COLOURS colours besides the free ones: the rarest go to
    the nearest of those kept."""
    from PIL import Image
    px = list(img.get_flattened_data() if hasattr(img, "get_flattened_data")
              else img.getdata())
    counts = {}
    for c in px:
        counts[c] = counts.get(c, 0) + 1
    own = sorted((c for c in counts if c not in FREE_COLOURS),
                 key=lambda c: -counts[c])
    if len(own) <= MAX_COLOURS:
        return img
    keep = own[:MAX_COLOURS] + list(FREE_COLOURS)
    def near(c):
        return min(keep, key=lambda k: sum((a - b) ** 2 for a, b in zip(c, k)))
    remap = {c: (c if c in keep else near(c)) for c in counts}
    out = Image.new("RGB", img.size)
    out.putdata([remap[c] for c in px])
    return out


# Screenshots that other ports already have, in order of preference.
GITHUB = ROOT.parent
EXISTING_SHOTS = [
    (GITHUB / "crisp-game-lib-portable-sdl-with-duktape" / "orig_pics", "{key}.es5.png"),
    (GITHUB / "crisp-game-lib-portable-sdl-with-duktape" / "Release" / "screenshots"
     / "Crisp Game Library Portable", "{KEY}.png"),
    (GITHUB / "crisp-game-lib-portable-sdl" / "metadata" / "screenshots", "{TITLE}.png"),
    (GITHUB / "crisp-game-lib-portable-funkey" / "meta" / "screenshots"
     / "Crisp Game Library Portable", "{TITLE}.png"),
]


def find_existing_shot(game):
    keys = {"key": re.sub(r"[^a-z0-9]", "", game["title"].lower()),
            "KEY": re.sub(r"[^A-Z0-9]", "", game["title"].upper()),
            "TITLE": game["title"].upper()}
    for folder, pattern in EXISTING_SHOTS:
        for k in ({"key": game["id"], "KEY": game["id"].upper(), "TITLE": game["title"].upper()}, keys):
            f = folder / pattern.format(**k)
            if f.exists():
                return f
    return None


def crisp_palette(dark):
    """cglp.c's colours (getRgb() and initColor()), index 0-14, and the
    border (md_clearScreen) as 15."""
    base = [0xEEEEEE, 0xE91E63, 0x4CAF50, 0xFFC107, 0x3F51B5, 0x9C27B0, 0x03A9F4,
            0x616161]
    out = []
    white = None
    for idx in range(15):
        i = idx - 8 + 1 if idx >= 8 else idx
        if dark and i in (0, 7):
            i = 7 - i
        v = base[i]
        c = [(v >> 16) & 255, (v >> 8) & 255, v & 255]
        if idx >= 8:
            c = [x // 2 if dark else white[k] - (white[k] - x) // 2
                 for k, x in enumerate(c)]
        if idx == 0:
            white = c
        out.append(tuple(c))
    if dark:
        out[0] = tuple(x // 6 for x in out[4])
    g = 0x10 if dark else 0xE0
    out.append((g, g, g))
    return out


def title_band(img, game, pal):
    from PIL import Image
    font = font_bits()
    band = Image.new("RGB", (PANEL, 9), pal[15])
    img.paste(band, (0, 0))
    t = game["title"].upper()[:PANEL // 6]
    draw_text(img, font, t, (PANEL - text_width(t, 1)) // 2, 1, 1, pal[7])


def convert_shot(src, game):
    """Another port's screenshot as the CHGame shows the game: the view
    scaled to its size on the panel, in crisp's colours, on the border."""
    from PIL import Image
    pal = crisp_palette(game["dark"])
    vx, vy = game["viewX"], game["viewY"]
    s = min(PANEL / vx, PANEL / vy, 1.0)
    pw, ph = int(vx * s), int(vy * s)
    im = Image.open(src).convert("RGB").resize((pw, ph), Image.NEAREST)
    cache = {}
    def near(c):
        if c not in cache:
            cache[c] = min(pal[:15], key=lambda k: sum((a - b) ** 2 for a, b in zip(c, k)))
        return cache[c]
    px = im.get_flattened_data() if hasattr(im, "get_flattened_data") else im.getdata()
    im.putdata([near(c) for c in px])
    out = Image.new("RGB", (PANEL, PANEL), pal[15])
    out.paste(im, ((PANEL - pw) // 2, (PANEL - ph) // 2))
    title_band(out, game, pal)
    png = OUT / "shots" / f"{game['id']}.png"
    png.parent.mkdir(parents=True, exist_ok=True)
    reduce_colours(out).save(png, optimize=True)
    return png


def screenshot(gcc, game, mode="auto", refresh=False):
    """The game's cart picture: screenshots/<id>.png when the repository has
    it; otherwise made (and saved there)."""
    kept = SHOTS / f"{game['id']}.png"
    if kept.exists() and not refresh:
        game["shotSource"] = "kept"
        return kept
    png = make_screenshot(gcc, game, mode)
    if png:
        SHOTS.mkdir(exist_ok=True)
        shutil.copy2(png, kept)
        return kept
    return None


def make_screenshot(gcc, game, mode="auto"):
    if mode != "rendered":
        src = find_existing_shot(game)
        if src:
            game["shotSource"] = str(src)
            return convert_shot(src, game)
        if mode == "existing":
            return None
    game["shotSource"] = "rendered"
    return render_shot(gcc, game)


def host_build(gcc, game, name, defines):
    """tools/shot/shot_host.c with this port's library and the game, built
    for the PC. Returns the program, or None."""
    if not gcc:
        return None
    d = OUT / "shot" / game["id"]
    d.mkdir(parents=True, exist_ok=True)
    (d / "shot_select.c").write_text(
        '#include "cglp.h"\n'
        f"void {game['func']}(void);\n"
        f"void addGames() {{ {game['func']}(); }}\n", encoding="utf-8")
    lib = [str(f) for f in sorted((SKETCH / "src").glob("*.c"))
           if not f.name.startswith("game") and f.name != "cglpFloat.c"]
    exe = d / f"{name}.exe"
    cmd = [gcc, "-O1", "-w", "-fsingle-precision-constant", "-fcommon",
           f"-I{SKETCH / 'src'}"] + [f"-D{k}={v}" for k, v in defines] + [
           "-o", str(exe), str(ROOT / "tools" / "shot" / "shot_host.c"),
           str(d / "shot_select.c"), str(game["file"])] + lib + ["-lm"]
    p = subprocess.run(cmd, capture_output=True, text=True, errors="replace")
    if p.returncode != 0:
        (d / f"{name}-compile.txt").write_text(p.stdout + p.stderr, encoding="utf-8")
        return None
    return exe


# The most hit boxes each game used in a frame, measured on the PC; kept in
# the repository (like the screenshots) so a build needs no host compiler.
PEAKS = ROOT / "hitbox_peaks.json"
MEASURE_SECONDS = 40


def measure_peak(gcc, game):
    """Plays the game for MEASURE_SECONDS with room for 4096 hit boxes and
    returns the most a frame used, or None."""
    exe = host_build(gcc, game, "measure", [("MAX_HIT_BOX_COUNT", 4096)])
    if not exe:
        return None
    try:
        p = subprocess.run([str(exe), str(exe.parent / "measure.ppm"),
                            str(MEASURE_SECONDS)],
                           capture_output=True, text=True, timeout=300)
    except subprocess.TimeoutExpired:
        return None
    m = re.search(r"hitboxes (\d+)", p.stdout)
    return int(m.group(1)) if m and p.returncode == 0 else None


def measure_peaks(games, gcc, jobs, remeasure=False):
    """Fills game["hitboxPeak"] from hitbox_peaks.json, measuring the games
    it lacks (or all, with remeasure) when a host gcc is there."""
    peaks = json.loads(PEAKS.read_text(encoding="utf-8")) if PEAKS.exists() else {}
    todo = [g for g in games if remeasure or g["id"] not in peaks]
    if todo and gcc:
        print(f"Measuring the hit boxes of {len(todo)} games on the PC ...")
        with cf.ThreadPoolExecutor(max_workers=jobs) as ex:
            for g, n in zip(todo, ex.map(lambda g: measure_peak(gcc, g), todo)):
                if n is not None:
                    peaks[g["id"]] = n
        PEAKS.write_text(json.dumps(dict(sorted(peaks.items())), indent=1) + "\n",
                         encoding="utf-8")
    for g in games:
        g["hitboxPeak"] = peaks.get(g["id"])


def render_shot(gcc, game):
    if not gcc:
        return None
    """The game played for a few seconds on the PC by tools/shot/shot_host.c
    with the port's own library: its busiest frame, as the CHGame shows it,
    with the title on top. Returns the PNG's path or None."""
    from PIL import Image
    exe = host_build(gcc, game, "shot", [])
    if not exe:
        return None
    ppm = exe.parent / "shot.ppm"
    try:
        p = subprocess.run([str(exe), str(ppm)], capture_output=True, timeout=60)
    except subprocess.TimeoutExpired:
        return None
    if p.returncode != 0 or not ppm.exists():
        return None
    png = OUT / "shots" / f"{game['id']}.png"
    png.parent.mkdir(parents=True, exist_ok=True)
    img = reduce_colours(Image.open(ppm).convert("RGB"))
    img.save(png, optimize=True)
    return png


# ------------------------------------------------------------------ cart

# What each binary is made of, and the licence files that go with it.
LICENSE_FILES = [
    ("LICENSE", ROOT / "LICENSE_abagames.txt"),          # games, crisp-game-lib-portable
    ("LICENSE-sdl-port", ROOT / "LICENSE_sdl_port.txt"),  # the C ports of the games
    ("LICENSE-chgame-port", ROOT / "LICENSE"),            # this port
    ("LICENSE-CHGame-library", ROOT / "licenses" / "CHGame-library-LICENSE.txt"),
    ("NOTICE-CHGame-library", ROOT / "licenses" / "CHGame-library-NOTICE.txt"),
    ("LICENSE-CHGfx", ROOT / "licenses" / "CHGfx-LICENSE.txt"),
    ("LICENSE-CHGfx-Apache-2.0", ROOT / "licenses" / "CHGfx-LICENSE.Apache-2.0.txt"),
]

CREDITS = ("Games and crisp-game-lib by ABA Games "
           "(https://github.com/abagames/crisp-game-lib-games, "
           "https://github.com/abagames/crisp-game-lib, "
           "https://github.com/abagames/crisp-game-lib-portable). "
           "C ports of the games and the CHGame port by joyrider3774 "
           "(https://github.com/joyrider3774/crisp-game-lib-portable-sdl, "
           f"{REPO_URL}). CHGame handheld, board package, CHGame library and CHGfx "
           "by bateske (https://github.com/bateske/CHGame).")


def game_entry(g, boards, ok):
    """A game's info.json entry and its files, or (None, {}) when it built
    for no board."""
    entries = {}
    bins = []
    for b in boards:
        if (g["id"], b) in ok:
            name = f"{g['id']}/{b}.bin"
            entries[name] = (OUT / "bin" / b / f"{g['id']}.bin").read_bytes()
            bins.append({"device": b, "filename": name})
    if not bins:
        return None, {}
    if g.get("shot"):
        entries[f"{g['id']}/cart.png"] = Path(g["shot"]).read_bytes()
    for name, src in LICENSE_FILES:
        entries[f"{g['id']}/{name}"] = src.read_bytes()
    ig = {
        "id": g["id"],
        "title": g["title"][:31],
        "folder": g["folder"],
        "author": "ABA Games & joyrider3774",
        "description": info_text(g, g.get("originalUrl")),
        "genre": "Arcade",
        "license": "MIT",
        "url": REPO_URL,
        "sourceUrl": f"{REPO_URL}/blob/main/games/{g['file'].name}",
        "licenseFiles": [f"{g['id']}/{name}" for name, _ in LICENSE_FILES],
        "buttons": controls(g),
        "binaries": bins,
    }
    if g.get("shot"):
        ig["cartImage"] = f"{g['id']}/cart.png"
    return ig, entries


def write_zip(path, info, entries):
    path.parent.mkdir(parents=True, exist_ok=True)
    # The way chcart writes: info.json first, then sorted paths, 1980 dates.
    with zipfile.ZipFile(path, "w", zipfile.ZIP_DEFLATED, compresslevel=9) as z:
        def add(name, data):
            zi = zipfile.ZipInfo(name, date_time=(1980, 1, 1, 0, 0, 0))
            zi.compress_type = zipfile.ZIP_DEFLATED
            z.writestr(zi, data)
        add("info.json", json.dumps(info, indent=2).encode())
        for name in sorted(entries):
            add(name, entries[name])


def cart_info(title, info_games, menu=None):
    info = {
        "schemaVersion": 1,
        "title": title,
        "description": "crisp-game-lib games by ABA Games on the CHGame, through "
                       "crisp-game-lib-portable. " + CREDITS,
        "author": "ABA Games & joyrider3774",
        "license": "MIT",
        "url": REPO_URL,
        "sourceUrl": REPO_URL,
        "date": time.strftime("%Y-%m-%d"),
        "games": info_games,
    }
    if menu:
        info["menu"] = menu
    return info


def cart_games(games, results, boards):
    """The games that go on the carts: built for every board. The covers'
    game counts come from this list too."""
    ok = {(r["id"], r["board"]) for r in results if r["status"] == "ok"}
    return [g for g in games if all((g["id"], b) in ok for b in boards)]


def write_carts(games, results, boards, all_path, single_dir, covers=None):
    """The cart with every game, and a cart of its own for each game."""
    ok = {(r["id"], r["board"]) for r in results if r["status"] == "ok"}
    # A game that failed for any board is left off: every game on the cart
    # installs on every board.
    failed = {r["id"] for r in results if r["status"] != "ok"}
    games = [g for g in games if g["id"] not in failed]
    all_games, all_entries = [], {}
    covers = covers or {}
    if single_dir.exists():  # carts of games no longer built
        for f in single_dir.glob("*.chgame"):
            f.unlink()
    for g in games:
        ig, entries = game_entry(g, boards, ok)
        if ig is None:
            continue
        all_games.append(ig)
        all_entries.update(entries)
        single = dict(ig)
        single.pop("folder")  # alone on a cart: at the top of the menu
        write_zip(single_dir / f"{g['id']}.chgame", cart_info(g["title"], [single]),
                  entries)
    if all_games:
        menu = {}
        if covers.get(""):
            all_entries["menu/cover.png"] = Path(covers[""]).read_bytes()
            menu["cover"] = "menu/cover.png"
        folders = []
        for name in sorted({g["folder"] for g in all_games}):
            if covers.get(name):
                fn = f"menu/folder-{name.replace('#', 'other')}.png"
                all_entries[fn] = Path(covers[name]).read_bytes()
                folders.append({"name": name, "cover": fn})
        if folders:
            menu["folders"] = folders
        write_zip(all_path, cart_info("Crisp Game Lib", all_games, menu), all_entries)
    return len(all_games)


# ------------------------------------------------------------------ package

# The release as one zip (no zips inside it): the cart with every game at
# its root, each game's own cart in carts/, and an SD card's
# files per board, in a CRISP GAME LIB menu folder with the letters inside.
# The card's files are made by chcart (tools/chcart in bateske/CHGame: the
# menu index, the CHG files and the pictures, as spec/card.md has them).
PACKAGE_FOLDER = "CRISP GAME LIB"
DEFAULT_CHGAME_TOOLS = ROOT.parent / "CHGame" / "tools"

PACKAGE_README = """Crisp Game Lib for the CHGame
=============================

{games} crisp-game-lib games by ABA Games, for the CHGame Rev0 and Rev1.
{url}

crisp-games.chgame
    Every game on one cart, in a menu folder per letter. With the CHGame
    tools: chgame cart deploy crisp-games.chgame --card E:\\
    (it brings its own menu: the card's MENU.IDX, MENU.BG, COVER.PIC and
    SYSTEM.PIC are replaced by the cart's).

carts/<game>.chgame
    Each game on a cart of its own.

sdcard-rev0/, sdcard-rev1/
    The files of an SD card, for your board (the board is printed on the
    CHGame; a card's games install on that board only). They put the games
    in a "{folder}" menu folder, with a folder per letter inside it.
    - An empty card, or one without a menu of its own: copy everything in
      the folder for your board to the card's root.
    - A card that already has games: copy only GAMES/{short} into the
      card's GAMES folder. If the card has no GAMES/MENU.IDX, copy that file
      too: it names the folder "{folder}" (without it the menu shows it as
      {short}). Your other games stay listed as before.
    The card must be FAT32 or FAT16.

Games and crisp-game-lib by ABA Games; the C ports and this port by
joyrider3774; the CHGame by bateske. Each cart holds the licences.
"""


def load_chcart(tools_dir):
    """chcart's zipio and runtime from a bateske/CHGame checkout's tools/,
    or None if there is none."""
    tools_dir = Path(tools_dir)
    if not (tools_dir / "chcart" / "runtime.py").exists():
        return None
    if str(tools_dir) not in sys.path:
        sys.path.insert(0, str(tools_dir))
    from chcart import runtime, zipio  # noqa: E402
    return zipio, runtime


def write_package(path, all_cart, single_dir, boards, chcart):
    """The release zip (see PACKAGE_FOLDER above). Returns the number of
    files in it."""
    zipio, runtime = chcart
    issues = []
    cart = zipio.load(str(all_cart), issues)
    for i in issues:
        if i.error:
            raise RuntimeError(f"{all_cart}: {i}")
    built = {g.id for g in cart.games}
    # The same cart one folder down: every game under CRISP GAME LIB.
    for g in cart.games:
        g.folder = f"{PACKAGE_FOLDER}/{g.folder}" if g.folder else PACKAGE_FOLDER
    cart.folder_covers = {f"{PACKAGE_FOLDER}/{k}": v for k, v in cart.folder_covers.items()}
    cart.folder_backgrounds = {f"{PACKAGE_FOLDER}/{k}": v
                               for k, v in cart.folder_backgrounds.items()}
    if cart.cover:
        cart.folder_covers[PACKAGE_FOLDER] = cart.cover
    cart.launch = None
    entries = {"crisp-games.chgame": Path(all_cart).read_bytes()}
    for f in sorted(single_dir.glob("*.chgame")):
        if f.stem in built:
            entries[f"carts/{f.name}"] = f.read_bytes()
    short = None
    for board in boards:
        for p, data in runtime.prepare(cart, board).items():
            entries[f"sdcard-{board}/{p}"] = data
            if p.count("/") == 2 and short is None:
                short = p.split("/")[1]
    entries["README.txt"] = PACKAGE_README.format(
        games=len(cart.games), url=REPO_URL, folder=PACKAGE_FOLDER,
        short=short or "?").replace("\n", "\r\n").encode("ascii")
    path.parent.mkdir(parents=True, exist_ok=True)
    with zipfile.ZipFile(path, "w", zipfile.ZIP_DEFLATED, compresslevel=9) as z:
        for name in sorted(entries):
            zi = zipfile.ZipInfo(name, date_time=(1980, 1, 1, 0, 0, 0))
            zi.compress_type = zipfile.ZIP_DEFLATED
            z.writestr(zi, entries[name])
    return len(entries)


# ------------------------------------------------------------------ excluded

def read_excluded():
    if not EXCLUDED.exists():
        return {}
    out = {}
    for line in EXCLUDED.read_text(encoding="utf-8").splitlines():
        gid, _, why = line.partition("#")
        if gid.strip():
            out[gid.strip()] = why.strip()
    return out


def unexclude(built):
    """Takes the games that now build off excluded_games.txt."""
    if not EXCLUDED.exists():
        return
    ids = {g["id"] for g in built}
    lines = EXCLUDED.read_text(encoding="utf-8").splitlines()
    keep = [l for l in lines if l.startswith("#") or l.split("#")[0].strip() not in ids]
    if len(keep) != len(lines):
        EXCLUDED.write_text("\n".join(keep) + "\n", encoding="utf-8")
        print(f"{len(lines) - len(keep)} games built now: taken off {EXCLUDED.name}")


def write_excluded(failed):
    have = read_excluded()
    why = {}
    for r in failed:
        if r["id"] not in have:
            why.setdefault(r["id"], []).append(f"{r['board']}: {r['error'] or 'failed'}")
    if not why:
        return
    lines = [] if EXCLUDED.exists() else [
        "# Games that do not fit the CHGame (tools/build_all.py skips them).",
        "# One id a line; after # why. Delete a line to try the game again.",
    ]
    lines += [f"{gid:<20} # {'; '.join(sorted(set(v)))}" for gid, v in sorted(why.items())]
    with open(EXCLUDED, "a", encoding="utf-8") as f:
        f.write("\n".join(lines) + "\n")
    print(f"Added {len(why)} games to {EXCLUDED.name}")


# ------------------------------------------------------------------ main

def main():
    global OUT, WRITE_STATE, EMULATOR
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--games", help="comma-separated game names (file stems "
                    "without 'game', e.g. PinClimb); default: all")
    ap.add_argument("--boards", default="rev0,rev1")
    ap.add_argument("--jobs", type=int, default=os.cpu_count() or 4)
    ap.add_argument("--cli", help="path of arduino-cli")
    ap.add_argument("--flags", default="", help="extra -D flags for every build")
    ap.add_argument("--no-cart", action="store_true")
    ap.add_argument("--include-excluded", action="store_true",
                    help="build the games in excluded_games.txt too")
    ap.add_argument("--write-excluded", action="store_true",
                    help="add the games that failed to excluded_games.txt")
    ap.add_argument("--rebuild", help="compile only these game ids (comma-"
                    "separated); every other game keeps its result from out/report.csv")
    ap.add_argument("--opt", choices=["Os", "O2"],
                    help="optimization for every game in this run (default: game_opts.json, else Os)")
    ap.add_argument("--out", help="another output folder (an experiment): the repository's "
                    "plans, peaks and lists are read but not written")
    ap.add_argument("--fresh", action="store_true",
                    help="ignore build_plans.json: try every game from the defaults")
    ap.add_argument("--no-build", action="store_true",
                    help="no compiling: screenshots and carts from the binaries "
                    "and report.csv of an earlier run")
    ap.add_argument("--no-shots", action="store_true",
                    help="no screenshots (cart pictures)")
    ap.add_argument("--gcc", help="path of a host gcc, for the screenshots")
    ap.add_argument("--emulator", help="chg_headless, to measure each build's stack "
                    "(default: ../chgame_emulator/build/; without it stack_peaks.json is used)")
    ap.add_argument("--no-emulator", action="store_true")
    ap.add_argument("--remeasure", action="store_true",
                    help="measure every game's hit boxes again (hitbox_peaks.json)")
    ap.add_argument("--refresh-shots", action="store_true",
                    help="make the pictures in screenshots/ again")
    ap.add_argument("--shots", choices=["auto", "rendered", "existing"], default="auto",
                    help="cart pictures: another port's screenshot when there is one, "
                    "else rendered (auto); always rendered; only existing ones")
    ap.add_argument("--cart", default=str(OUT / "crisp-games.chgame"))
    ap.add_argument("--package", default=str(OUT / "crisp-game-lib-chgame.zip"),
                    help="the release zip: the carts and each board's SD card files")
    ap.add_argument("--chgame-tools", default=os.environ.get("CHGAME_TOOLS", str(DEFAULT_CHGAME_TOOLS)),
                    help="tools/ of a bateske/CHGame checkout, for the SD card files in the "
                         "package (default: $CHGAME_TOOLS, else ../CHGame/tools)")
    ap.add_argument("--no-package", action="store_true")
    a = ap.parse_args()

    if a.out:
        OUT = Path(a.out).resolve()
        WRITE_STATE = False
        if a.cart == str(ROOT / "out" / "crisp-games.chgame"):
            a.cart = str(OUT / "crisp-games.chgame")
        if a.package == str(ROOT / "out" / "crisp-game-lib-chgame.zip"):
            a.package = str(OUT / "crisp-game-lib-chgame.zip")
    cli = a.cli or next((c for c in DEFAULT_CLI if c and Path(c).exists()), None)
    if not cli:
        sys.exit("arduino-cli not found: pass --cli")
    boards = [b.strip() for b in a.boards.split(",") if b.strip()]

    games = [scan_game(p) for p in sorted(GAMES.glob("game*.c"))]
    excluded = read_excluded()
    if excluded and not a.include_excluded:
        skipped = [g["id"] for g in games if g["id"] in excluded]
        games = [g for g in games if g["id"] not in excluded]
        if skipped:
            print(f"Skipping {len(skipped)} games in {EXCLUDED.name}")
    if a.games:
        want = {w.strip().lower() for w in a.games.split(",")}
        games = [g for g in games if g["stem"].lower() in want or g["id"] in want]
        if not games:
            sys.exit("no such games")
    for g in games:
        g["fb"] = framebuffer_size(g["viewX"], g["viewY"])
    save_ids(games)
    assign_folders(games)
    urls = original_urls()
    for g in games:
        g["originalUrl"] = urls.get(g["title"].upper(), "")
    host_gcc = a.gcc or next((c for c in DEFAULT_GCC if c and Path(c).exists()), None)
    measure_peaks(games, host_gcc, a.jobs, a.remeasure)
    if not a.no_emulator:
        EMULATOR = a.emulator or next((e for e in DEFAULT_EMU if e and Path(e).exists()), None)
    print("Stack: measured in " + EMULATOR if EMULATOR else
          "Stack: no emulator, checked against stack_peaks.json")
    stack_peaks = json.loads(STACK_PEAKS.read_text(encoding="utf-8")) if STACK_PEAKS.exists() else {}
    for g in games:
        g["stackPeak"] = stack_peaks.get(g["id"])
    opts = json.loads(GAME_OPTS.read_text(encoding="utf-8")) if GAME_OPTS.exists() else {}
    for g in games:
        g["opt"] = a.opt or opts.get(g["id"], "Os")
    remembered = {} if a.fresh else read_build_plans()
    for g in games:
        g["plans"] = remembered.get(g["id"], {})

    jobs = [(g, b) for b in boards for g in games]
    prior = []
    if a.no_build or a.rebuild:
        only = set() if a.no_build else {x.strip().lower() for x in a.rebuild.split(",")}
        jobs = [(g, b) for g, b in jobs if g["id"] in only]
        keep = {(g["id"], b) for b in boards for g in games} - {(g["id"], b) for g, b in jobs}
        if (OUT / "report.csv").exists():
            with open(OUT / "report.csv", newline="", encoding="utf-8") as f:
                for r in csv.DictReader(f):
                    if (r["id"], r["board"]) in keep:
                        prior.append(dict(r, tier=r["ram_tier"], fbUsed=r["framebuffer"],
                                          hbLimit=r.get("hitbox_limit", "")))
    print(f"{len(games)} games x {len(boards)} boards = {len(jobs)} builds, "
          f"{a.jobs} at a time")

    # The first build of each board and framebuffer size compiles the core
    # into arduino-cli's cache; those run first and alone, so the parallel
    # builds after them only read the cache.
    warm, rest, seen = [], [], set()
    for g, b in jobs:
        key = (b, g["fb"])
        (rest if key in seen else warm).append((g, b))
        seen.add(key)

    results, lock, done = [], threading.Lock(), [0]
    t0 = time.time()

    for n in range(a.jobs):
        _free_slots.put(n)

    @in_slot
    def run(gb):
        g, b = gb
        r = build(cli, g, b, a.flags)
        with lock:
            results.append(r)
            done[0] += 1
            mark = "ok " if r["status"] == "ok" else "ERR"
            print(f"[{done[0]:3}/{len(jobs)}] {mark} {b} {g['id']:<20} "
                  f"flash {r['flash'] or '-':>6} ram {r['ram'] or '-':>6} tier {r['tier']} "
                  f"{r['error'][:80]}", flush=True)

    by_id = {g["id"]: g for g in games}
    with cf.ThreadPoolExecutor(max_workers=min(a.jobs, len(warm)) or 1) as ex:
        list(ex.map(run, warm))
    with cf.ThreadPoolExecutor(max_workers=a.jobs) as ex:
        list(ex.map(run, rest))
    results += prior
    if WRITE_STATE:
        save_build_plans([r for r in results if r not in prior])
    if EMULATOR and WRITE_STATE:
        for g in games:
            if g.get("stackPeak"):
                stack_peaks[g["id"]] = max(stack_peaks.get(g["id"], 0), g["stackPeak"])
        STACK_PEAKS.write_text(json.dumps(dict(sorted(stack_peaks.items())), indent=1) + "\n",
                               encoding="utf-8")

    OUT.mkdir(exist_ok=True)
    report = OUT / "report.csv"
    with open(report, "w", newline="", encoding="utf-8") as f:
        wr = csv.writer(f)
        wr.writerow(["id", "title", "board", "status", "flash", "ram", "view",
                     "framebuffer", "mouse", "ram_tier", "hitbox_peak", "hitbox_limit",
                     "stack", "warning", "seconds", "error"])
        for r in sorted(results, key=lambda r: (r["id"], r["board"])):
            g = by_id[r["id"]]
            wr.writerow([r["id"], g["title"], r["board"], r["status"], r["flash"],
                         r["ram"], f"{g['viewX']}x{g['viewY']}",
                         r.get("fbUsed") or f"{g['fb'][0]}x{g['fb'][1]}", int(g["usesMouse"]),
                         r["tier"], g.get("hitboxPeak", ""), r.get("hbLimit", ""), r.get("stack", ""),
                         "hit boxes over the limit: collisions lost"
                         if g.get("hitboxPeak") and r.get("hbLimit")
                         and int(g["hitboxPeak"]) > int(r["hbLimit"]) else "",
                         r["seconds"], r["error"]])
    failed = [r for r in results if r["status"] != "ok"]
    if a.write_excluded and a.include_excluded and WRITE_STATE:
        unexclude(cart_games(games, results, boards))
    if a.write_excluded and failed and WRITE_STATE:
        write_excluded(failed)
    print(f"\n{len(results) - len(failed)} built, {len(failed)} failed, "
          f"{time.time() - t0:.0f} s. Report: {OUT / 'report.csv'}")

    if not a.no_shots:
        gcc = a.gcc or next((c for c in DEFAULT_GCC if c and Path(c).exists()), None)
        if not gcc:
            print("No host gcc: only the pictures kept in screenshots/")
        if True:
            with cf.ThreadPoolExecutor(max_workers=a.jobs) as ex:
                for g, png in zip(games, ex.map(lambda g: screenshot(gcc, g, a.shots, a.refresh_shots), games)):
                    g["shot"] = png
            missing = [g["id"] for g in games if not g.get("shot")]
            n_existing = sum(1 for g in games if g.get("shot")
                             and g.get("shotSource") != "rendered")
            n_kept = sum(1 for g in games if g.get("shotSource") == "kept")
            n_rendered = sum(1 for g in games if g.get("shotSource") == "rendered")
            print(f"Screenshots: {n_kept} kept in screenshots/, "
                  f"{n_existing - n_kept} from other ports, {n_rendered} rendered")
            print(f"Screenshots: {len(games) - len(missing)} of {len(games)}"
                  + (f"; none for {', '.join(missing)}" if missing else ""))

    if not a.no_cart:
        n = write_carts(games, results, boards, Path(a.cart), OUT / "carts",
                        make_covers(cart_games(games, results, boards)))
        print(f"Carts: {a.cart} ({n} games), and one each in {OUT / 'carts'}")
        if n and not a.no_package:
            chcart = load_chcart(a.chgame_tools)
            if chcart is None:
                print(f"Package: left out, no chcart in {a.chgame_tools} (--chgame-tools: "
                      "tools/ of a bateske/CHGame checkout)")
            else:
                pkg = Path(a.package)
                k = write_package(pkg, Path(a.cart), OUT / "carts", boards, chcart)
                print(f"Package: {pkg} ({k} files, {pkg.stat().st_size // 1024} KB)")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
