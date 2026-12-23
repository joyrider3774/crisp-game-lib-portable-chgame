/// \cond
#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#else
#define EMSCRIPTEN_KEEPALIVE
#endif

#ifdef PLAYDATE_ARM_DEVICE
#include "pd_api.h"
extern PlaydateAPI *pd;
#endif

#include <math.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "cglp.h"
#include "machineDependent.h"
#include "menu.h"
#include "particle.h"
#include "random.h"
#include "sound.h"
#include "textPattern.h"
#include "vector.h"

// CHGame port: hot loops run from SRAM (flash has 3 wait states and no
// cache on the CH32X035).
// (with the soft float, the "core" group: only CGLP_FLASH_CODE moves them
// to flash)
#if defined(__riscv) && !defined(CGLP_FLASH_CODE) && !defined(CGLP_FLASH_COLL)
#define CGLP_RAMFUNC(name) \
  __attribute__((section(".gnu.linkonce.r.app." #name), noinline, aligned(4)))
#else
#define CGLP_RAMFUNC(name)
#endif

#ifdef CGLP_COUNTERS
// Debug counters (CGLP_COUNTERS builds only), read from RAM by a tool:
// rects this frame, the most in a frame, hit box tests in all.
volatile uint32_t cglpCounters[4];
#define CGLP_COUNT(i, n) (cglpCounters[i] += (n))
#else
#define CGLP_COUNT(i, n)
#endif

// CHGame port: the drawing calls are kept out of line. Each returns a
// 269-byte Collision; inlined into a game's update() (LTO), their locals pile
// up in its stack frame and the stack, 2 KB, overflows into the statics.
#define CGLP_API __attribute__((noinline))

#define STATE_TITLE 0
#define STATE_IN_GAME 1
#define STATE_GAME_OVER 2
/// \endcond

//! A variable incremented by one every 1/60 of a second (readonly).
int ticks;
//! Game score.
float score;
//! A variable that is one at the beginning of the game, two after 1 minute, and
//! increasing by one every minute (readonly).
float difficulty;
//! Set the color for drawing rectangles, particles, texts, and characters.
//! Setting the color prior to `text()` and `character()` will recolor the
//! pixel art. Use `color = BLACK` to restore and use the original colors.
//! Colors are `WHITE`, `RED`, `GREEN`, `YELLOW`, `BLUE`, `PURPLE`, `CYAN`,
//! `BLACK`, `LIGHT_*` and `TRANSPARENT`.
int color;
//! Set the thickness for drawing `line()`, `bar()` and `arc()`.
float thickness;
//! A value from 0 to 1 that defines where the center coordinates are on the
//! `bar()`, default: 0.5.
float barCenterPosRatio;
//! Options for drawing `text()` and `character()`.
CharacterOptions characterOptions;
//! If `hasCollision` is set to `true`, the drawn rectangle will have no
//! collision with other rectangles. Used to improve performance.
bool hasCollision;
//! Tempo of background music.
float tempo = 120;
//! Input state from the buttons (readonly).
Input input;
//! Input state (used to get input on title screen) (readonly).
Input currentInput;
//! Set to `true` when the menu screen is open (readonly).
bool isInMenu;
//! Set to `true` when in the gameover pause state (readonly).
bool isInGameOver;
//! current game index (readonly)
int currentGameIndex = 0;


static int state;
static bool hasTitle;
static bool isShowingScore;
static bool isBgmEnabled;
static int viewSizeX, viewSizeY;

static char *title;
static char *description;
static char (*characters)[CHARACTER_HEIGHT][CHARACTER_WIDTH + 1];
static int charactersCount;
static Options options;
static void (*update)(void);
void (*onResetGame)(Game *game) = NULL;

// Collision
/// \cond
// CHGame port: 12 B instead of 28 (positions are whole pixels anyway).
typedef struct {
  int8_t rectIndex;
  int8_t textIndex;
  int8_t characterIndex;
  int16_t x, y, w, h;
} HitBox;

// CHGame port: RAM allows a few hundred. A game that draws more in one
// frame than this loses the collisions of the rest (see addHitBox()).
#ifndef MAX_HIT_BOX_COUNT
#define MAX_HIT_BOX_COUNT 256
#endif
/// \endcond
static HitBox hitBoxes[MAX_HIT_BOX_COUNT];
static int hitBoxesIndex;
// The most hit boxes any frame has used (tools/shot/shot_host.c reports it,
// to size MAX_HIT_BOX_COUNT for each game).
int cglpHitBoxPeak;

// CHGame port: every draw call starts by clearing its Collision; clearing
// all of it with word stores, from SRAM, beats setting its 135 used flags one
// byte at a time from flash.
CGLP_RAMFUNC(initCollision)
static void initCollision(Collision *collision) {
  uint8_t *p = (uint8_t *)collision;
  uint8_t *end = p + sizeof(Collision);
  while (((uintptr_t)p & 3) && p < end) *p++ = 0;
  for (; p + 4 <= end; p += 4) *(uint32_t *)p = 0;
  while (p < end) *p++ = 0;
}

static inline __attribute__((always_inline)) void testHitBox(
    Collision *cl, const HitBox *hb, int x, int y, int w, int h) {
  int ox = x - hb->x;
  int oy = y - hb->y;
  if (-w < ox && ox < hb->w && -h < oy && oy < hb->h) {
    CGLP_COUNT(1, 1);
    if (hb->rectIndex >= 0) {
      cl->isColliding.rect[hb->rectIndex] = true;
    }
    if (hb->textIndex >= 0) {
      cl->isColliding.text[hb->textIndex] = true;
    }
    if (hb->characterIndex >= 0) {
      cl->isColliding.character[hb->characterIndex] = true;
    }
  }
}

#ifdef CGLP_HIT_GRID
// CHGame port, for games that draw hundreds of hit boxes a frame (each new
// one is tested against all those before it: n^2 / 2 tests): each axis is cut
// into bins (one before the view, four across it, one after), and each bin
// keeps a bitset of the hit boxes that reach into it. A test only looks at
// the boxes in the bins its box reaches into (widened by a unit each side),
// and still makes the exact test above, so the result is the same.
#define GRID_BINS 6
#define GRID_WORDS ((MAX_HIT_BOX_COUNT + 31) / 32)
static uint32_t gridX[GRID_BINS][GRID_WORDS], gridY[GRID_BINS][GRID_WORDS];
static int viewSizeXForGrid, viewSizeYForGrid;

static inline __attribute__((always_inline)) int gridBin(int v, int size) {
  if (v < 0) return 0;
  if (v >= size) return GRID_BINS - 1;
  return 1 + v * 4 / size;
}

// the index of the lowest set bit (no ctz instruction on this chip)
static inline __attribute__((always_inline)) int lowBit(uint32_t m) {
  static const uint8_t DEBRUIJN[32] = {0,  1,  28, 2,  29, 14, 24, 3,  30, 22, 20,
                                       15, 25, 17, 4,  8,  31, 27, 13, 23, 21, 19,
                                       16, 7,  26, 12, 18, 6,  11, 5,  10, 9};
  return DEBRUIJN[((m & (0u - m)) * 0x077CB531u) >> 27];
}

static void gridClear() { memset(gridX, 0, sizeof(gridX)); memset(gridY, 0, sizeof(gridY)); }

static void gridAdd(int i, const HitBox *hb) {
  int x0 = gridBin(hb->x - 1, viewSizeXForGrid), x1 = gridBin(hb->x + hb->w, viewSizeXForGrid);
  int y0 = gridBin(hb->y - 1, viewSizeYForGrid), y1 = gridBin(hb->y + hb->h, viewSizeYForGrid);
  uint32_t bit = 1u << (i & 31);
  int word = i >> 5;
  for (int b = x0; b <= x1; b++) gridX[b][word] |= bit;
  for (int b = y0; b <= y1; b++) gridY[b][word] |= bit;
}
#endif

// Checks against the first `count` hit boxes of this frame.
CGLP_RAMFUNC(checkHitBox)
static void checkHitBoxes(Collision *cl, const HitBox *hitBox, int count) {
  CGLP_COUNT(2, count);
  const int x = hitBox->x, y = hitBox->y, w = hitBox->w, h = hitBox->h;
#ifdef CGLP_HIT_GRID
  if (count > 32) {
    int x0 = gridBin(x - 1, viewSizeXForGrid), x1 = gridBin(x + w, viewSizeXForGrid);
    int y0 = gridBin(y - 1, viewSizeYForGrid), y1 = gridBin(y + h, viewSizeYForGrid);
    int words = (count + 31) >> 5;
    for (int word = 0; word < words; word++) {
      uint32_t mx = 0, my = 0;
      for (int b = x0; b <= x1; b++) mx |= gridX[b][word];
      for (int b = y0; b <= y1; b++) my |= gridY[b][word];
      uint32_t m = mx & my;
      if (word == words - 1 && (count & 31)) m &= (1u << (count & 31)) - 1;
      while (m) {
        int bit = lowBit(m);
        m &= m - 1;
        testHitBox(cl, &hitBoxes[(word << 5) + bit], x, y, w, h);
      }
    }
    return;
  }
#endif
  const HitBox *hb = hitBoxes;
  for (int i = count; i > 0; i--, hb++) {
    testHitBox(cl, hb, x, y, w, h);
  }
}

static void checkHitBox(Collision *cl, const HitBox *hitBox) {
  checkHitBoxes(cl, hitBox, hitBoxesIndex);
}

// Drawing
/// \cond
#define MAX_DRAWING_HIT_BOXES_COUNT 64
/// \endcond
// CHGame port: a shape's rectangles go straight into hitBoxes, but each is
// only checked against the hit boxes from before the shape began (as the
// original's separate drawingHitBoxes buffer did), which saves that buffer.
static int drawingHitBoxesStart;
static int drawingHitBoxesIndex;
static void addHitBox(const HitBox *hb);

static void beginAddingRects() {
  drawingHitBoxesStart = hitBoxesIndex;
  drawingHitBoxesIndex = 0;
}

static void addRect(bool isAlignCenter, float x, float y, float w, float h,
                    Collision *hitCollision) {
  CGLP_COUNT(0, 1);
  if (isAlignCenter) {
    x -= w / 2;
    y -= h / 2;
  }
  if (w < 0) {
    x += w;
    w = -w;
  }
  if (h < 0) {
    y += h;
    h = -h;
  }  
  if (color == TRANSPARENT && !hasCollision) {
    return;
  }
  int ix = cglpFloorInt(x), iy = cglpFloorInt(y);  // (once, for both below)
  if (hasCollision) {
    HitBox hb;
    hb.rectIndex = color;
    hb.textIndex = hb.characterIndex = -1;
    hb.x = (int16_t)ix;
    hb.y = (int16_t)iy;
    hb.w = (int16_t)cglpFloorInt(w);
    hb.h = (int16_t)cglpFloorInt(h);
    checkHitBoxes(hitCollision, &hb, drawingHitBoxesStart);
    if (color > TRANSPARENT &&
        drawingHitBoxesIndex < MAX_DRAWING_HIT_BOXES_COUNT) {
      addHitBox(&hb);
      drawingHitBoxesIndex++;
    }
  }
  if (color == TRANSPARENT) {
    return;
  }
  // CHGame port: the platform layer clips to the view, so only what is
  // entirely outside it is left out here, in whole pixels (the original
  // clipped in floats first). As before, a rectangle less than a pixel wide
  // or high inside the view is not drawn.
  if (ix >= viewSizeX || iy >= viewSizeY) {
    return;
  }
  float vw = x < 0 ? w + x : w, vh = y < 0 ? h + y : h;
  if (vw < 1 || vh < 1) {
    return;
  }
  md_drawRect(x, y, w, h, color);
}
static bool isShownTooManyHitBoxesMessage = false;
static void addHitBox(const HitBox *hb) {
  if (hitBoxesIndex < MAX_HIT_BOX_COUNT) {
    hitBoxes[hitBoxesIndex] = *hb;
#ifdef CGLP_HIT_GRID
    gridAdd(hitBoxesIndex, hb);
#endif
    hitBoxesIndex++;
    if (hitBoxesIndex > cglpHitBoxPeak) {
      cglpHitBoxPeak = hitBoxesIndex;
    }
  } else {
    if (!isShownTooManyHitBoxesMessage) {
      consoleLog("too many hit boxes");
      isShownTooManyHitBoxesMessage = true;
    }
  }
}

static void endAddingRects() {}

//! Draw a rectangle. Returns information on objects that collided while
//! drawing.
CGLP_API Collision rect(float x, float y, float w, float h) {
  Collision hitCollision;
  initCollision(&hitCollision);
  beginAddingRects();
  addRect(false, x, y, w, h, &hitCollision);
  endAddingRects();
  return hitCollision;
}

//! Draw a box. Returns information on objects that collided while drawing.
CGLP_API Collision box(float x, float y, float w, float h) {
  Collision hitCollision;
  initCollision(&hitCollision);
  beginAddingRects();
  addRect(true, x, y, w, h, &hitCollision);
  endAddingRects();
  return hitCollision;
}

static void drawLine(float x, float y, float ox, float oy,
                     Collision *hitCollision) {
  int t = floor(thickness);
  if (t < 3) {
    t = 3;
  } else if (t > 10) {
    t = 10;
  }
  float lx = fabsf(ox);
  float ly = fabsf(oy);
  // A line is approximated by placing "rn" thickness x thickness squares
  // evenly spaced from one end to the other (spacing = dominant-axis
  // length / (rn - 1)), so gap-free coverage requires spacing <= t, i.e.
  // rn - 1 >= len / t, i.e. rn >= len / t + 1. Plain ceil(len / t) (without
  // the "+ 1") only guarantees rn >= len / t, which is NOT the same bound -
  // whenever len / t already lands on an exact integer, ceil() leaves it
  // unchanged instead of bumping up by one, and the resulting spacing ends
  // up bigger than thickness: a real, provable gap between adjacent
  // squares, not merely a floor()-rounding artifact.
  float rn = ceilf(lx > ly ? lx / t : ly / t) + 1;
  if (rn < 3) {
    rn = 3;
  } else if (rn > 99) {
    rn = 99;
  }
  ox /= (rn - 1);
  oy /= (rn - 1);
  // CHGame port: rn is a whole number (3..99), so the count is an int: the
  // original's int-to-float compare cost a soft-float conversion and
  // compare every square.
  int rni = (int)rn;
  for (int i = 0; i < rni; i++) {
    addRect(true, x, y, thickness, thickness, hitCollision);
    x += ox;
    y += oy;
  }
}

//! Draw a line. Returns information on objects that collided while drawing.
CGLP_API Collision line(float x1, float y1, float x2, float y2) {
  Collision hitCollision;
  initCollision(&hitCollision);
  beginAddingRects();
  drawLine(x1, y1, x2 - x1, y2 - y1, &hitCollision);
  endAddingRects();
  return hitCollision;
}

//! Draw a bar. Returns information on objects that collided while drawing.
CGLP_API Collision bar(float x, float y, float length, float angle) {
  Collision hitCollision;
  initCollision(&hitCollision);
  Vector l;
  rotate(vectorSet(&l, length, 0), angle);
  Vector p;
  vectorSet(&p, x - l.x * barCenterPosRatio, y - l.y * barCenterPosRatio);
  beginAddingRects();
  drawLine(p.x, p.y, l.x, l.y, &hitCollision);
  endAddingRects();
  return hitCollision;
}

//! Draw a arc. Returns information on objects that collided while drawing.
CGLP_API Collision arc(float centerX, float centerY, float radius, float angleFrom,
              float angleTo) {
  Collision hitCollision;
  initCollision(&hitCollision);
  beginAddingRects();
  float af, ao;
  if (angleFrom > angleTo) {
    af = angleTo;
    ao = angleFrom - angleTo;
  } else {
    af = angleFrom;
    ao = angleTo - angleFrom;
  }
  if (ao < 0.01f) {
    return hitCollision;
  }
  if (ao < 0) {
    ao = 0;
  } else if (ao > M_PI * 2) {
    ao = M_PI * 2;
  }
  int lc = ceilf(ao * sqrtf(radius * 0.25f));
  if (lc < 1) {
    lc = 1;
  } else if (lc > 36) {
    lc = 36;
  }
  float ai = ao / lc;
  float a = af;
  float p1x = radius * cosf(a) + centerX;
  float p1y = radius * sinf(a) + centerY;
  float p2x, p2y;
  float ox, oy;
  for (int i = 0; i < lc; i++) {
    a += ai;
    p2x = radius * cosf(a) + centerX;
    p2y = radius * sinf(a) + centerY;
    ox = p2x - p1x;
    oy = p2y - p1y;
    drawLine(p1x, p1y, ox, oy, &hitCollision);
    p1x = p2x;
    p1y = p2y;
  }
  endAddingRects();
  return hitCollision;
}

// Text and character
/// \cond
// CHGame port: palette indices two to a byte, 26 B an entry (was 140).
typedef struct {
  uint8_t grid[CHARACTER_HEIGHT][MD_GRID_STRIDE];
  int8_t hbX, hbY, hbW, hbH;
  int hash;
} CharacterPattern;
/// \endcond

static CharacterPattern characterPatterns[MAX_CACHED_CHARACTER_PATTERN_COUNT];
static int characterPatternsCount;
static int characterPatternsNext;  // the entry a full cache recycles next

static void initCharacter() {
  characterPatternsCount = characterPatternsNext = 0;
  characterOptions.isMirrorX = characterOptions.isMirrorY = false;
  characterOptions.rotation = 0;
}

static char *colorGridChars = "wrgybpclRGYBPCL";

static void setColorGrid(const char grid[CHARACTER_HEIGHT][CHARACTER_WIDTH + 1],
                         CharacterPattern *cp, int colorIndex) {
  memset(cp->grid, MD_TRANSPARENT | (MD_TRANSPARENT << 4), sizeof(cp->grid));
  Vector leftTop;
  vectorSet(&leftTop, CHARACTER_WIDTH, CHARACTER_HEIGHT);
  Vector rightBottom;
  vectorSet(&rightBottom, 0, 0);
  for (int y = 0; y < CHARACTER_HEIGHT; y++) {
    for (int x = 0; x < CHARACTER_WIDTH; x++) {
      int gx = x;
      int gy = y;
      if (characterOptions.isMirrorX) {
        gx = CHARACTER_WIDTH - gx - 1;
      }
      if (characterOptions.isMirrorY) {
        gy = CHARACTER_HEIGHT - gy - 1;
      }
      if (characterOptions.rotation == 1) {
        int tx = gx;
        gx = gy;
        gy = CHARACTER_WIDTH - tx - 1;
      } else if (characterOptions.rotation == 2) {
        gx = CHARACTER_WIDTH - gx - 1;
        gy = CHARACTER_HEIGHT - gy - 1;
      } else if (characterOptions.rotation == 3) {
        int tx = gx;
        gx = CHARACTER_HEIGHT - gy - 1;
        gy = tx;
      }
      char gc = grid[gy][gx];
      char *ci = gc == 0 ? NULL : strchr(colorGridChars, gc);
      if (ci != NULL) {
        int c = colorIndex == BLACK ? (int)(ci - colorGridChars) : colorIndex;
        uint8_t *b = &cp->grid[y][x >> 1];
        *b = (x & 1) ? (uint8_t)((*b & 0x0F) | (c << 4))
                     : (uint8_t)((*b & 0xF0) | c);
        if (x < leftTop.x) {
          leftTop.x = x;
        }
        if (y < leftTop.y) {
          leftTop.y = y;
        }
        if (x > rightBottom.x) {
          rightBottom.x = x;
        }
        if (y > rightBottom.y) {
          rightBottom.y = y;
        }
      }
    }
  }
  cp->hbX = (int8_t)leftTop.x;
  cp->hbY = (int8_t)leftTop.y;
  cp->hbW = (int8_t)clamp(rightBottom.x - leftTop.x + 1, 0, CHARACTER_WIDTH);
  cp->hbH = (int8_t)clamp(rightBottom.y - leftTop.y + 1, 0, CHARACTER_HEIGHT);
}

static int getHashFromIntegers(int *values, int count) {
  int hash = 23;
  for (int i = 0; i < count; i++) {
    hash = hash * 37 + values[i];
  }
  return hash;
}


// CHGame port: the cache is keyed by everything a pattern depends on, packed
// into one int (exact, so two patterns can never share an entry), and the
// character's position comes in as whole pixels too (ix, iy: floor of x, y)
// for the culling and the hit box; x and y still go to the platform layer.
static void drawCharacter(int index, float x, float y, int ix, int iy,
                          bool _hasCollision, bool isText,
                          Collision *hitCollision) {
  if ((isText && (index < '!' || index > '~')) ||
      (!isText && (index < 'a' || index > 'z'))) {
    return;
  }
  int hash = index | (isText << 7) | ((color + 1) << 8) |
             (characterOptions.isMirrorX << 13) |
             (characterOptions.isMirrorY << 14) |
             ((characterOptions.rotation & 0xFF) << 15);
  CharacterPattern *cp = NULL;
  for (int i = 0; i < characterPatternsCount; i++) {
    if (characterPatterns[i].hash == hash) {
      cp = &characterPatterns[i];
      break;
    }
  }
  if (cp == NULL) {
    // A full cache recycles its entries in turn rather than stop drawing.
    if (characterPatternsCount < MAX_CACHED_CHARACTER_PATTERN_COUNT) {
      cp = &characterPatterns[characterPatternsCount++];
    } else {
      cp = &characterPatterns[characterPatternsNext];
      characterPatternsNext =
          (characterPatternsNext + 1) % MAX_CACHED_CHARACTER_PATTERN_COUNT;
    }
    cp->hash = hash;
    if (isText) {
      char grid[CHARACTER_HEIGHT][CHARACTER_WIDTH + 1];
      const uint8_t *bits = textPatternBits[index - '!'];
      for (int gy = 0; gy < CHARACTER_HEIGHT; gy++) {
        for (int gx = 0; gx < CHARACTER_WIDTH; gx++) {
          grid[gy][gx] = (bits[gy] >> gx) & 1 ? 'l' : ' ';
        }
        grid[gy][CHARACTER_WIDTH] = '\0';
      }
      setColorGrid(grid, cp, color);
    } else {
      setColorGrid(characters[index - 'a'], cp, color);
    }
  }
  if (color > TRANSPARENT && ix > -CHARACTER_WIDTH && ix < viewSizeX &&
      iy > -CHARACTER_HEIGHT && iy < viewSizeY) {
    md_drawCharacter((const uint8_t(*)[MD_GRID_STRIDE])cp->grid, x, y);
  }
  if (hasCollision && _hasCollision) {
    HitBox hb;
    hb.textIndex = isText ? index : -1;
    hb.characterIndex = !isText ? index : -1;
    hb.rectIndex = -1;
    hb.x = (int16_t)(ix + cp->hbX);
    hb.y = (int16_t)(iy + cp->hbY);
    hb.w = cp->hbW;
    hb.h = cp->hbH;
    checkHitBox(hitCollision, &hb);
    if (color > TRANSPARENT) {
      addHitBox(&hb);
    }
  }
}

static Collision drawCharacters(char *msg, float x, float y, bool _hasCollision,
                                bool isText) {
  Collision hitCollision;
  initCollision(&hitCollision);
  int ml = strlen(msg);
  x -= CHARACTER_WIDTH / 2;
  y -= CHARACTER_HEIGHT / 2;
  int iy = cglpFloorInt(y);
  for (int i = 0; i < ml; i++) {
    drawCharacter(msg[i], x, y, cglpFloorInt(x), iy, _hasCollision, isText,
                  &hitCollision);
    x += 6;
  }
  return hitCollision;
}

//! Draw a text. Returns information on objects that collided while drawing.
CGLP_API Collision text(char *msg, float x, float y) {
  return drawCharacters(msg, x, y, true, true);
}

//! Draw a pixel art. Returns information on objects that collided while
//! drawing. You can define pixel arts (6x6 dots) of characters with
//! `characters` array.
CGLP_API Collision character(char *msg, float x, float y) {
  return drawCharacters(msg, x, y, true, false);
}

// Color
/// \cond
ColorRgb colorRgbs[COLOR_COUNT];
/// \endcond
static ColorRgb whiteRgb;

static ColorRgb getRgb(int index, bool isDarkColor) {
  int rgbValues[] = {
      0xeeeeee, 0xe91e63, 0x4caf50, 0xffc107,
      0x3f51b5, 0x9c27b0, 0x03a9f4, 0x616161,
  };
  int i = index >= LIGHT_RED ? index - LIGHT_RED + RED : index;
  if (isDarkColor) {
    if (i == 0) {
      i = 7;
    } else if (i == 7) {
      i = 0;
    }
  }
  int v = rgbValues[i];
  ColorRgb cr;
  cr.r = (v & 0xff0000) >> 16;
  cr.g = (v & 0xff00) >> 8;
  cr.b = v & 0xff;
  if (index >= LIGHT_RED) {
    cr.r = isDarkColor ? cr.r / 2 : whiteRgb.r - (whiteRgb.r - cr.r) / 2;
    cr.g = isDarkColor ? cr.g / 2 : whiteRgb.g - (whiteRgb.g - cr.g) / 2;
    cr.b = isDarkColor ? cr.b / 2 : whiteRgb.b - (whiteRgb.b - cr.b) / 2;
  }
  if (index == WHITE) {
    whiteRgb = cr;
  }
  return cr;
}

static void initColor() {
  bool isDarkColor = options.isDarkColor;
  for (int i = 0; i < COLOR_COUNT; i++) {
    colorRgbs[i] = getRgb(i, isDarkColor);
  }
  if (isDarkColor) {
    colorRgbs[WHITE].r = colorRgbs[BLUE].r / 6;
    colorRgbs[WHITE].g = colorRgbs[BLUE].g / 6;
    colorRgbs[WHITE].b = colorRgbs[BLUE].b / 6;
  }
  md_setColors((const unsigned char(*)[3])colorRgbs, COLOR_COUNT);
}

static void clearView() {
  md_clearView(WHITE);
}

static int savedColor;
static CharacterOptions savedCharacterOptions;

static void resetColorAndCharacterOptions() {
  color = BLACK;
  characterOptions.isMirrorX = characterOptions.isMirrorY = false;
  characterOptions.rotation = 0;
}

static void saveCurrentColorAndCharacterOptions() {
  savedColor = color;
  savedCharacterOptions = characterOptions;
  resetColorAndCharacterOptions();
}

static void loadCurrentColorAndCharacterOptions() {
  color = savedColor;
  characterOptions = savedCharacterOptions;
}

// Sound
//! Play a sound effect. Type are `COIN`, `LASER`, `EXPLOSION`, `POWER_UP`,
//! `HIT`, `JUMP`, `SELECT`, `CLICK` and `RANDOM`.
void play(int type) { playSoundEffect(type); }

//! Enable playing background music and sound effects.
void enableSound() {
  isSoundEnabled = true;
  md_setSoundEnabled(1);
}

//! Disable playing background music and sound effects.
void disableSound() {
  isSoundEnabled = false;
  md_setSoundEnabled(0);
}

//! Toggle sound playing flag.
void toggleSound() {
  if (isSoundEnabled) {
    disableSound();
  } else {
    enableSound();
  }
}

// Score
static int prevScore;
static int hiScore;

/// \cond
typedef struct {
  char str[9];
  Vector pos;
  float vy;
  int ticks;
} ScoreBoard;

#define MAX_SCORE_BOARD_COUNT 8
/// \endcond
static ScoreBoard scoreBoards[MAX_SCORE_BOARD_COUNT];
static int scoreBoardsIndex;

static void initScore() {
  score = prevScore = 0;
  hiScore = md_loadHiScore();
}

static void initScoreBoards() {
  for (int i = 0; i < MAX_SCORE_BOARD_COUNT; i++) {
    scoreBoards[i].ticks = 0;
  }
  scoreBoardsIndex = 0;
}

static void updateScoreBoards() {
  saveCurrentColorAndCharacterOptions();
  for (int i = 0; i < MAX_SCORE_BOARD_COUNT; i++) {
    ScoreBoard *sb = &scoreBoards[i];
    if (sb->ticks > 0) {
      drawCharacters(sb->str, sb->pos.x, sb->pos.y, false, true);
      sb->pos.y += sb->vy;
      sb->vy *= 0.9f;
      sb->ticks--;
    }
  }
  loadCurrentColorAndCharacterOptions();
}

//! Add score points and draw additional score on the screen. You can also add
//! score points simply by adding the `score` variable.
void addScore(float value, float x, float y) {
  score += value;
  int v = (int)value;
  if (v == 0 || v > 9999999) {
    return;
  }
  ScoreBoard *sb = &scoreBoards[scoreBoardsIndex];
  if (v > 0) {
    sb->str[0] = '+';
    sb->str[1] = '\0';
  } else {
    sb->str[0] = '\0';
  }
  strcat(sb->str, intToChar(v));
  int l = strlen(sb->str);
  sb->pos.x = x - l * CHARACTER_WIDTH / 2;
  sb->pos.y = y - CHARACTER_HEIGHT / 2;
  sb->vy = -2;
  sb->ticks = 30;
  scoreBoardsIndex++;
  if (scoreBoardsIndex >= MAX_SCORE_BOARD_COUNT) {
    scoreBoardsIndex = 0;
  }
}

static void drawScore() {
  if (!isShowingScore) {
    return;
  }
  saveCurrentColorAndCharacterOptions();
  color = BLACK;
  char sc[16];
  int s = state == STATE_IN_GAME ? (int)score : prevScore;
  strncpy(sc, intToChar(s), 15);
  drawCharacters(sc, 3, 3, false, true);
  strcpy(sc, "HI ");
  strncat(sc, intToChar(hiScore), 15);
  drawCharacters(sc, viewSizeX - strlen(sc) * 6 + 2, 3, false, true);
  loadCurrentColorAndCharacterOptions();
}

//! Add particles.
void particle(float x, float y, float count, float speed, float angle,
              float angleWidth) {
  addParticle(x, y, count, speed, angle, angleWidth);
}

// Input and replay
static void clearButtonState(ButtonState *bs) {
  bs->isPressed = bs->isJustPressed = bs->isJustReleased = false;
}

static bool isInputJustInitialized;

static void initInput() {
  clearButtonState(&input.left);
  clearButtonState(&input.right);
  clearButtonState(&input.up);
  clearButtonState(&input.down);
  clearButtonState(&input.b);
  clearButtonState(&input.a);
  currentInput = input;
  isInputJustInitialized = true;
}

static void updateButtonState(ButtonState *bs, bool isPressed) {
  bs->isJustPressed = isPressed && !bs->isPressed;
  bs->isJustReleased = !isPressed && bs->isPressed;
  bs->isPressed = isPressed;
}

static void updateButtons(Input *input, bool left, bool right, bool up,
                          bool down, bool b, bool a) {
  updateButtonState(&input->left, left);
  updateButtonState(&input->right, right);
  updateButtonState(&input->up, up);
  updateButtonState(&input->down, down);
  updateButtonState(&input->b, b);
  updateButtonState(&input->a, a);
  bool isPressed = left || right || up || down || b || a;
  input->isJustPressed = isPressed && !input->isPressed;
  input->isJustReleased = !isPressed && input->isPressed;
  input->isPressed = isPressed;
}

//! Set whether or not each button is pressed.
//! This function must be called from the machine dependent input handling step.
EMSCRIPTEN_KEEPALIVE
void setButtonState(bool left, bool right, bool up, bool down, bool b, bool a) {
  updateButtons(&currentInput, left, right, up, down, b, a);
  if (isInputJustInitialized) {
    currentInput.left.isJustReleased = currentInput.right.isJustReleased =
        currentInput.up.isJustReleased = currentInput.down.isJustReleased =
            currentInput.b.isJustReleased = currentInput.a.isJustReleased =
                false;
    isInputJustInitialized = false;
  }
}

void setMousePos(float x, float y) 
{ 
  currentInput.pos.x = x;
  currentInput.pos.y = y;
}

static void updateInput() { input = currentInput; }

/// \cond
// CHGame port: inputs are kept as runs (input bits, frames), so a long play
// fits in a few hundred bytes. Recording stops when the buffer is full.
#ifndef MAX_RECORDED_INPUT_RUNS
#define MAX_RECORDED_INPUT_RUNS 128
#endif
/// \endcond
static uint32_t replayRandomSeed;
static uint8_t recordedInputs[MAX_RECORDED_INPUT_RUNS][2];
static int recordedInputCount;  // runs
static int recordedInputIndex;
static int recordedInputRunPos;
static bool isReplayRecorded;
static bool isReplaying;
static Random gameRandom;

static void initReplay() { isReplayRecorded = isReplaying = false; }

static void recordInput() {
  uint8_t bits = (input.left.isPressed << 5) | (input.right.isPressed << 4) |
                 (input.up.isPressed << 3) | (input.down.isPressed << 2) |
                 (input.b.isPressed << 1) | input.a.isPressed;
  if (recordedInputCount > 0) {
    uint8_t *last = recordedInputs[recordedInputCount - 1];
    if (last[0] == bits && last[1] < 255) {
      last[1]++;
      return;
    }
  }
  if (recordedInputCount >= MAX_RECORDED_INPUT_RUNS) {
    return;
  }
  recordedInputs[recordedInputCount][0] = bits;
  recordedInputs[recordedInputCount][1] = 1;
  recordedInputCount++;
}

static void initRecord(uint32_t randomSeed) {
  replayRandomSeed = randomSeed;
  setRandomSeed(&gameRandom, randomSeed);
  recordedInputCount = 0;
  isReplayRecorded = true;
  updateInput();
  recordInput();
}

static bool replayInput() {
  if (recordedInputIndex >= recordedInputCount) {
    return false;
  }
  uint8_t ri = recordedInputs[recordedInputIndex][0];
  if (++recordedInputRunPos >= recordedInputs[recordedInputIndex][1]) {
    recordedInputRunPos = 0;
    recordedInputIndex++;
  }
  bool left = (ri & 0x20) >> 5;
  bool right = (ri & 0x10) >> 4;
  bool up = (ri & 0x8) >> 3;
  bool down = (ri & 0x4) >> 2;
  bool b = (ri & 0x2) >> 1;
  bool a = ri & 0x1;
  updateButtons(&input, left, right, up, down, b, a);
  return true;
}

static void startReplay() {
  setRandomSeed(&gameRandom, replayRandomSeed);
  recordedInputIndex = 0;
  recordedInputRunPos = 0;
  isReplaying = true;
  replayInput();
}

static void stopReplay() { isReplaying = false; }

// Utilities
//! Get a random float value of [low, high).
float rnd(float low, float high) { return getRandom(&gameRandom, low, high); }

//! Get a random int value of [low, high - 1].
int rndi(int low, int high) { return getIntRandom(&gameRandom, low, high); }

//! Print a message to the console (the same arguments as for printf can be
//! used).
void consoleLog(char *format, ...) {
  // CHGame port: no printf (it costs kilobytes); the format is passed as is.
  md_consoleLog(format);
}

//! Clamp a value to [low, high].
float clamp(float v, float low, float high) {
  return fmaxf(low, fminf(v, high));
}

//! Wrap a value to [low, high).
float wrap(float v, float low, float high) {
  float w = high - low;
  float o = v - low;
  if (o >= 0) {
    return fmodf(o, w) + low;
  } else {
    float wv = w + fmodf(o, w) + low;
    if (wv >= high) {
      wv -= w;
    }
    return wv;
  }
}

static char numberCharBuffer[12];

//! Convert a value of type `int` to a value of type `char*`.
char *intToChar(int v) {
  char *p = numberCharBuffer + sizeof(numberCharBuffer) - 1;
  unsigned int u = v < 0 ? 0u - (unsigned int)v : (unsigned int)v;
  *p = '\0';
  do {
    *--p = (char)('0' + u % 10);
    u /= 10;
  } while (u > 0);
  if (v < 0) {
    *--p = '-';
  }
  // Callers keep the pointer; return it at the buffer's start, as before.
  memmove(numberCharBuffer, p, numberCharBuffer + sizeof(numberCharBuffer) - p);
  return numberCharBuffer;
}

// In game
static Random gameSeedRandom;

static void resetDrawState() {
  resetColorAndCharacterOptions();
  thickness = 3;
  barCenterPosRatio = 0.5f;
  hasCollision = true;
}

static void initInGame() {
  state = STATE_IN_GAME;
  stopReplay();
  if (prevScore > hiScore) {
    hiScore = prevScore;
  }
  score = 0;
  initScoreBoards();
  initParticle();
  resetDrawState();
  if (isBgmEnabled) {
    isPlayingBgm = true;
  }
  ticks = -1;
  // CHGame port: the seed made at boot would give the same games after
  // every power-on; mix in the time the player pressed start.
  initRecord(nextRandom(&gameSeedRandom) ^ md_randomSeed());
}

static void updateInGame() {
  clearView();
  updateInput();
  recordInput();
  update();
  updateParticles();
  updateScoreBoards();
}

// Title
/// \cond
#define MAX_DESCRIPTION_LINE_COUNT 5
#define MAX_DESCRIPTION_STRLEN 32
/// \endcond
static char descriptions[MAX_DESCRIPTION_LINE_COUNT]
                        [MAX_DESCRIPTION_STRLEN + 1];
static int descriptionLineCount;
static int descriptionX;

static void parseDescription() {
  descriptionLineCount = 0;
  int dl = 0;
  char *line = description;
  while (strlen(line) > 0) {
    char *ni = strchr(line, '\n');
    int ll = ni == NULL ? strlen(line) : ni - line;
    int lln = ll;
    if (lln > MAX_DESCRIPTION_STRLEN) {
      lln = MAX_DESCRIPTION_STRLEN;
    }
    strncpy(descriptions[descriptionLineCount], line, lln);
    descriptions[descriptionLineCount][lln] = '\0';
    if (lln > dl) {
      dl = lln;
    }
    descriptionLineCount++;
    if (descriptionLineCount >= MAX_DESCRIPTION_LINE_COUNT) {
      break;
    }
    if (ni == NULL) {
      break;
    }
    line += ll + 1;
  };
  descriptionX = (viewSizeX - dl * CHARACTER_WIDTH) / 2;
}

static void initTitle() {
  state = STATE_TITLE;
  ticks = -1;
  resetDrawState();
  if (isReplayRecorded) {
    initParticle();
    resetDrawState();
    startReplay();
  }
}

static void updateTitle() {
  clearView();
  if (currentInput.isJustPressed) {
    initInGame();
    return;
  }
  if (isReplaying) {
    if (!replayInput()) {
      ticks = -1;
      startReplay();
    } else {
      update();
      updateParticles();
    }
  }
  saveCurrentColorAndCharacterOptions();
  drawCharacters(title, (viewSizeX - strlen(title) * CHARACTER_WIDTH) / 2,
                 viewSizeY * 0.25f, false, true);
  if (ticks > 30) {
    for (int i = 0; i < descriptionLineCount; i++) {
      drawCharacters(descriptions[i], descriptionX,
                     options.viewSizeY * 0.55f + i * CHARACTER_HEIGHT, false,
                     true);
    }
  }
  loadCurrentColorAndCharacterOptions();
}

// Game over
static int gameOverTicks;
static char *gameOverText = "GAME OVER";

static void drawGameOver() {
  drawCharacters(gameOverText,
                 (viewSizeX - strlen(gameOverText) * CHARACTER_WIDTH) / 2,
                 viewSizeY * 0.5f, false, true);
}

static void initGameOver() {
  state = STATE_GAME_OVER;
  if (isReplaying) {
    stopReplay();
  } else {
    isPlayingBgm = false;
    prevScore = (int)score;
    if (prevScore > hiScore) {
      hiScore = prevScore;
      md_saveHiScore(hiScore);
    }
  }

  gameOverTicks = 0;
  saveCurrentColorAndCharacterOptions();
  drawGameOver();
  loadCurrentColorAndCharacterOptions();
}

static void updateGameOver() {
  isInGameOver = true;
  if (gameOverTicks == 20) {
    // saveCurrentColorAndCharacterOptions();
    // drawGameOver();    
    // loadCurrentColorAndCharacterOptions();
  }
  if (gameOverTicks > 20 && currentInput.isJustPressed) {
    isInGameOver = false;
    initInGame();
  } else if (hasTitle && gameOverTicks > 120) {
    isInGameOver = false;
    initTitle();
  }
  gameOverTicks++;
}

//! Transit to the game-over state.
void gameOver() { initGameOver(); }

static void resetGame(int gameIndex) {
  currentGameIndex = gameIndex;
  Game game = getGame(gameIndex);
  if (onResetGame)
    onResetGame(&game);
  title = game.title;
  description = game.description;
  characters = game.characters;
  charactersCount = game.charactersCount;
  options = game.options;
  viewSizeX = options.viewSizeX;
  viewSizeY = options.viewSizeY;
  update = game.update;
  md_initView(viewSizeX, viewSizeY);
  initColor();
  initCharacter();
  initScore();
  initParticle();
  initSound(title, description, options.soundSeed);
  initReplay();
  parseDescription();
  setRandomSeedWithTime(&gameSeedRandom);
  unsigned char cc = options.isDarkColor ? 0x10 : 0xe0;
  md_clearScreen(cc, cc, cc);
  resetDrawState();
  hasTitle = strlen(title) + strlen(description) > 0;
  if (hasTitle) {
    initTitle();
  } else {
    initInGame();
  }
  ticks = 0;
}

//! Go to the game selection menu screen.
void goToMenu() {
  isShowingScore = false;
  isBgmEnabled = false;
  isInMenu = true;
  isInGameOver = false;
  resetGame(0);
}

// Initialize
//! Restart another game specified by `gameIndex`.
void restartGame(int gameIndex) {
  isShowingScore = true;
  isBgmEnabled = true;
  isInMenu = false;
  resetGame(gameIndex);
}

//! Initialize all games and go to the game selection menu screen.
//! This function must be called from the machine dependent setup step.
EMSCRIPTEN_KEEPALIVE
void initGame() {
  initInput();
  addMenu();
  addGames();
  if (gameCount == 2) {
    restartGame(1);
  } else {
    goToMenu();
  }
}

//! Update game frames every 1/60 second.
//! This function must be called from the machine dependent update step.
EMSCRIPTEN_KEEPALIVE
void updateFrame() {
#ifdef CGLP_COUNTERS
  cglpCounters[0] = 0;
  cglpCounters[3]++;
#endif
  hitBoxesIndex = 0;
#ifdef CGLP_HIT_GRID
  viewSizeXForGrid = viewSizeX > 0 ? viewSizeX : 1;
  viewSizeYForGrid = viewSizeY > 0 ? viewSizeY : 1;
  gridClear();
#endif
  difficulty = (float)ticks / 60 / FPS + 1;
  if (state == STATE_TITLE) {
    updateTitle();
    drawScore();
  } else if (state == STATE_IN_GAME) {
    updateInGame();
    drawScore();
  } else if (state == STATE_GAME_OVER) {
    updateGameOver();
  }
  updateSound();
  ticks++;
  // CHGame port: SELECT toggles the sound and START held leaves for the SD
  // menu (the platform layer), so no button chords here.
}
