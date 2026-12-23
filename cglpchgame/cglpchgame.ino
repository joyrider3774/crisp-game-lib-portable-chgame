// crisp-game-lib-portable on the CHGame handheld.
//
// One crisp game per binary (src/gameSelect.h names it; tools/build_all.py
// builds every game and packs them into one .chgame cart for the SD menu).
// This file is the platform layer: drawing into CHGfx's 4 bpp framebuffer
// (palette = the 15 crisp colours + the border), the buttons, the buzzer
// through the CHGame library's audio engine, and the hi-score in flash.
//
// Controls: D-pad, A, B as in the game. SELECT: sound on/off.
// START: back to the SD game menu (at once: crisp games never use it).
// Games that use the mouse: the D-pad moves a cursor.
#include <CHGame.h>

extern "C" {
#include "src/cglp.h"
#include "src/gameSelect.h"
#include "src/sound.h"
}

#ifndef CGLP_GAME_ID
#define CGLP_GAME_ID 0
#endif

// Hot code runs from SRAM (flash has 3 wait states and no cache), unless
// the game needs that RAM (tools/build_all.py's plans): CGLP_FLASH_DRAW
// moves the character drawing here to flash, CGLP_FLASH_CODE that and the
// library's core (soft float, collisions, floors) too.
#if defined(CGLP_FLASH_CODE) || defined(CGLP_FLASH_DRAW)
#define CGLP_HOT(name) __attribute__((noinline))
#else
#define CGLP_HOT(name) RAMFUNC(name) __attribute__((aligned(4)))
#endif

// ---------------------------------------------------------------- view

// The panel is 128x128; the framebuffer (GFX_W x GFX_H, set per game by
// the build with -DGFX_W=.. -DGFX_H=..) need only hold the game's view, and
// is shown in the middle of the panel. A 100x100 game takes a 104x104
// framebuffer: 5.4 KB of RAM instead of 8.
static const int PANEL_W = 128;
static const int PANEL_H = 128;
static const int SCREEN_W = GFX_W;  // the framebuffer
static const int SCREEN_H = GFX_H;
static const uint8_t BORDER = 15;  // palette entry around the view
static const uint8_t PANEL_MADCTL = 0xC8, PANEL_COL = 2, PANEL_ROW = 3;
// The most of the panel the view may take. A game that needs the RAM is
// built with a smaller one (tools/build_all.py, in buildConfig.h): its view
// is drawn smaller, in a smaller framebuffer.
#ifndef CGLP_VIEW_MAX
#define CGLP_VIEW_MAX 128
#endif

static int viewW = 100, viewH = 100;  // the game's view, in its own units
static int viewPxW, viewPxH;          // ... and on the screen
static int offX, offY;                // the view's top left on the screen
static float scale = 1;
static bool unitScale = true;
// Coordinates go to 16.16 fixed point with one float multiply; after that
// the pixel edges are integer adds and shifts (the chip has no FPU).
static float scaleFxF = 65536.0f;  // scale * 65536
static int32_t scaleFx = 65536;

static inline int32_t toFx(float v) { return (int32_t)(v * scaleFxF); }
static inline int toScreenX(float x) { return offX + (toFx(x) >> 16); }
static inline int toScreenY(float y) { return offY + (toFx(y) >> 16); }

extern "C" void md_initView(int w, int h) {
  viewW = w;
  viewH = h;
  float sx = (float)CGLP_VIEW_MAX / w, sy = (float)CGLP_VIEW_MAX / h;
  float s = sx < sy ? sx : sy;
#ifndef CGLP_UPSCALE
  // A view that fits is drawn pixel for pixel; a bigger one is shrunk.
  if (s > 1) s = 1;
#endif
  scale = s;
  unitScale = s == 1;
  scaleFxF = s * 65536.0f;
  scaleFx = (int32_t)scaleFxF;
  viewPxW = (int)(w * s);
  viewPxH = (int)(h * s);
  if (viewPxW > SCREEN_W) viewPxW = SCREEN_W;  // a framebuffer built too small
  if (viewPxH > SCREEN_H) viewPxH = SCREEN_H;
  offX = (SCREEN_W - viewPxW) / 2;
  offY = (SCREEN_H - viewPxH) / 2;
}

extern "C" void md_setColors(const unsigned char rgb[][3], int count) {
  for (int i = 0; i < count && i < 15; i++) {
    gfx_setPaletteEntry(i, gfx_rgb(rgb[i][0], rgb[i][1], rgb[i][2]));
  }
}

extern "C" void md_clearScreen(unsigned char r, unsigned char g,
                               unsigned char b) {
  gfx_setPaletteEntry(BORDER, gfx_rgb(r, g, b));
  gfx_wait();
  // The whole panel, straight to the glass. In 12 bpp a fill only comes
  // out even when every nibble is the same, so the border is a grey.
  uint16_t grey = (uint16_t)(((r + g + b) / 3) >> 4);
  grey |= grey << 4;
  grey |= grey << 8;
  gfx_setPanelOffsets(PANEL_MADCTL, PANEL_COL, PANEL_ROW);
  gfx_directFillRect(0, 0, PANEL_W, PANEL_H, grey);
  // Then the framebuffer goes to the middle of the panel.
  gfx_setPanelOffsets(PANEL_MADCTL, PANEL_COL + (PANEL_W - SCREEN_W) / 2,
                      PANEL_ROW + (PANEL_H - SCREEN_H) / 2);
  gfx_resetClip();
  gfx_clear(BORDER);
  gfx_setClip(offX, offY, viewPxW, viewPxH);
}

extern "C" void md_clearView(int colorIndex) {
  gfx_fillRect(offX, offY, viewPxW, viewPxH, (uint8_t)colorIndex);
}

extern "C" void md_drawRect(float x, float y, float w, float h,
                            int colorIndex) {
  if (unitScale) {  // pixel for pixel: the edges are floors, no multiplies
    int x0 = offX + cglpFloorInt(x), y0 = offY + cglpFloorInt(y);
    int x1 = offX + cglpFloorInt(x + w), y1 = offY + cglpFloorInt(y + h);
    if (x1 <= x0) x1 = x0 + 1;
    if (y1 <= y0) y1 = y0 + 1;
    gfx_fillRect(x0, y0, x1 - x0, y1 - y0, (uint8_t)colorIndex);
    return;
  }
  int32_t fx = toFx(x), fy = toFx(y);
  int x0 = offX + (fx >> 16), y0 = offY + (fy >> 16);
  int x1 = offX + ((fx + toFx(w)) >> 16), y1 = offY + ((fy + toFx(h)) >> 16);
  if (x1 <= x0) x1 = x0 + 1;
  if (y1 <= y0) y1 = y0 + 1;
  gfx_fillRect(x0, y0, x1 - x0, y1 - y0, (uint8_t)colorIndex);
}

// A character's pixels, palette indices two to a byte (machineDependent.h).
static inline __attribute__((always_inline)) uint8_t gridPixel(const uint8_t *row, int x) {
  return (x & 1) ? (row[x >> 1] >> 4) : (row[x >> 1] & 0x0F);
}

// (C linkage from the declaration in machineDependent.h.)
CGLP_HOT(md_drawCharacter) void md_drawCharacter(
    const uint8_t grid[CHARACTER_HEIGHT][MD_GRID_STRIDE], float x, float y) {
  if (unitScale) {
    int bx = offX + cglpFloorInt(x), by = offY + cglpFloorInt(y);
    if (bx >= offX && by >= offY && bx + CHARACTER_WIDTH <= offX + viewPxW &&
        by + CHARACTER_HEIGHT <= offY + viewPxH) {
      // All of it in the view: straight into the framebuffer.
      uint8_t *line = gfx_fb + by * GFX_FB_STRIDE;
      for (int yy = 0; yy < CHARACTER_HEIGHT; yy++, line += GFX_FB_STRIDE) {
        const uint8_t *row = grid[yy];
        for (int xx = 0; xx < CHARACTER_WIDTH; xx++) {
          uint8_t c = gridPixel(row, xx);
          if (c == MD_TRANSPARENT) continue;
          int px = bx + xx;
          uint8_t *p = line + (px >> 1);
          *p = (px & 1) ? (uint8_t)((*p & 0x0F) | (c << 4)) : (uint8_t)((*p & 0xF0) | c);
        }
      }
      return;
    }
    for (int yy = 0; yy < CHARACTER_HEIGHT; yy++) {
      const uint8_t *row = grid[yy];
      for (int xx = 0; xx < CHARACTER_WIDTH; xx++) {
        uint8_t c = gridPixel(row, xx);
        if (c != MD_TRANSPARENT) gfx_pixel(bx + xx, by + yy, c);
      }
    }
    return;
  }
  int32_t fx = toFx(x), fy = toFx(y);
  int ex[CHARACTER_WIDTH + 1], ey[CHARACTER_HEIGHT + 1];
  for (int i = 0; i <= CHARACTER_WIDTH; i++) ex[i] = offX + ((fx + i * scaleFx) >> 16);
  for (int i = 0; i <= CHARACTER_HEIGHT; i++) ey[i] = offY + ((fy + i * scaleFx) >> 16);
  for (int yy = 0; yy < CHARACTER_HEIGHT; yy++) {
    int h = ey[yy + 1] - ey[yy];
    if (h <= 0) continue;
    const uint8_t *row = grid[yy];
    for (int xx = 0; xx < CHARACTER_WIDTH; xx++) {
      int w = ex[xx + 1] - ex[xx];
      if (w <= 0) continue;
      uint8_t c = gridPixel(row, xx);
      if (c != MD_TRANSPARENT) gfx_fillRect(ex[xx], ey[yy], w, h, c);
    }
  }
}

extern "C" void md_consoleLog(char *msg) { (void)msg; }

static uint32_t entropy;
extern "C" uint32_t md_randomSeed(void) {
  return micros() ^ (entropy * 2654435761u);
}

// ---------------------------------------------------------------- sound

static audio::Effect effects[SOUND_EFFECT_TYPE_COUNT];
static audio::Melody bgmMelody;

extern "C" void md_setSoundEffect(int type, const SoundStep *steps,
                                  int count) {
  if (type < 0 || type >= SOUND_EFFECT_TYPE_COUNT) return;
  // SoundStep has audio::Step's layout: hz, endHz (20 Hz units), ms (2 ms).
  effects[type].steps = (const audio::Step *)steps;
  effects[type].n = (uint8_t)count;
  effects[type].flags = 1;
}

extern "C" void md_playSoundEffect(int type) {
  if (type < 0 || type >= SOUND_EFFECT_TYPE_COUNT || effects[type].n == 0) {
    return;
  }
  audio::sfx((uint8_t)type);
}

extern "C" void md_setBgm(const uint8_t *notes, int count, int unitMs) {
  bgmMelody.notes = notes;
  bgmMelody.count = (uint8_t)count;
  bgmMelody.unitMs = (uint8_t)(unitMs > 255 ? 255 : (unitMs < 1 ? 1 : unitMs));
  bgmMelody.gapMs = 8;
}

extern "C" void md_playBgm(int isPlaying) {
  if (isPlaying && bgmMelody.count > 0) {
    audio::melody(bgmMelody, true);
  } else {
    audio::stopMusic();
  }
}

extern "C" void md_setSoundEnabled(int isEnabled) {
  audio::setOn(isEnabled != 0);
}

// ---------------------------------------------------------------- saving

// Every program shares the save pages; this game's records have a magic of
// their own: "cg" and the game's number in the cart.
static const uint32_t SAVE_MAGIC =
    (uint32_t)'c' | ((uint32_t)'g' << 8) | ((uint32_t)(CGLP_GAME_ID & 0xFFFF) << 16);
static const uint8_t SAVE_VERSION = 1;

struct SaveData {
  int32_t hiScore;
  uint8_t soundOn;
};
static SaveData saveData = {0, 1};
static bool saveDirty;

extern "C" int md_loadHiScore(void) { return saveData.hiScore; }

extern "C" void md_saveHiScore(int hiScore) {
  saveData.hiScore = hiScore;
  saveDirty = true;
}

// ---------------------------------------------------------------- loop

static bool usesMouse;
static float mouseX, mouseY;  // in view units

static void drawCursor() {
  int cx = toScreenX(mouseX), cy = toScreenY(mouseY);
  gfx_fillRect(cx - 3, cy, 7, 1, BLACK);
  gfx_fillRect(cx, cy - 3, 1, 7, BLACK);
  gfx_pixel(cx, cy, RED);
}

#ifdef CGLP_SHOW_FPS
static uint32_t fpsLast, fpsFrames;
static int fpsShown;
static void drawFps() {
  fpsFrames++;
  uint32_t now = millis();
  if (now - fpsLast >= 1000) {
    fpsShown = (int)fpsFrames;
    fpsFrames = 0;
    fpsLast = now;
  }
  gfx_fillRect(offX, offY, 12, 6, BLACK);
  text35(offX, offY, intToChar(fpsShown), RED);
}
#endif

// At power-on every free word between the end of the statics and the stack
// pointer gets a marker, so a RAM dump after a run shows how deep the stack
// went (tools/build_all.py measures every build in the emulator this way: a
// game whose stack does not fit leaves its RAM plan). About a millisecond,
// once.
extern "C" char _ebss[];
static void paintStack() {
  uint32_t *p = (uint32_t *)(((uintptr_t)_ebss + 3) & ~3u);
  uint32_t *end = (uint32_t *)__builtin_frame_address(0) - 32;
  while (p < end) *p++ = 0xA5C3E1F7u;
}

void setup() {
  paintStack();
  chgame.boot();
  chgame.startExits = false;  // START goes back at once (loop), not after 3 s
  gfx_begin(GFX_DIV2, GFX_12BPP);
  save::load(SAVE_MAGIC, SAVE_VERSION, saveData);
  audio::begin(effects, SOUND_EFFECT_TYPE_COUNT, saveData.soundOn != 0);
  chgame.setFrameRate(FPS);
  initGame();
  if (!saveData.soundOn) disableSound();
  usesMouse = getGame(currentGameIndex).usesMouse != 0;
  mouseX = viewW / 2.0f;
  mouseY = viewH / 2.0f;
}

void loop() {
  if (!chgame.nextFrame()) return;
  chgame.pollButtons();
  if (chgame.justPressedMask()) entropy = entropy * 31 + micros();

  if (chgame.justPressed(START_BUTTON)) {
    // Back to the game menu, but not before a new hi-score is in flash,
    // and with the buzzer silent: a tone still sounding would carry on
    // over the menu.
    audio::stopMusic();
    audio::setOn(false);  // stops the tone and leaves the buzzer's pin low
    gfx_wait();
    if (saveDirty) save::store(SAVE_MAGIC, SAVE_VERSION, saveData);
    chgame.exitToMenu();
  }

  if (chgame.justPressed(SELECT_BUTTON)) {
    toggleSound();
    saveData.soundOn = isSoundEnabled ? 1 : 0;
    saveDirty = true;
  }

  bool l = chgame.pressed(LEFT_BUTTON), r = chgame.pressed(RIGHT_BUTTON);
  bool u = chgame.pressed(UP_BUTTON), d = chgame.pressed(DOWN_BUTTON);
  if (usesMouse) {
    float step = viewW / 100.0f;
    if (l) mouseX -= step;
    if (r) mouseX += step;
    if (u) mouseY -= step;
    if (d) mouseY += step;
    mouseX = clamp(mouseX, 0, viewW - 1);
    mouseY = clamp(mouseY, 0, viewH - 1);
    setMousePos(mouseX, mouseY);
    l = r = u = d = false;
  }
  setButtonState(l, r, u, d, chgame.pressed(B_BUTTON),
                 chgame.pressed(A_BUTTON));
  audio::update();

  gfx_wait();  // the last frame has gone out: the framebuffer is ours
  if (saveDirty) saveDirty = !save::store(SAVE_MAGIC, SAVE_VERSION, saveData);
  updateFrame();
  if (usesMouse && !isInGameOver) drawCursor();
#ifdef CGLP_SHOW_FPS
  drawFps();
#endif
  gfx_flushAsync();
}
