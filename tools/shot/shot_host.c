// Screenshot renderer: the CHGame port's library and one game, built for the
// PC, with a platform layer that draws as the CHGame does (a 128x128 panel,
// the 15 crisp colours and a grey border, the view in the middle, shrunk to
// fit when bigger). It plays the game with scripted button presses, keeps
// the busiest gameplay frame, puts the title in a band at the top, and
// writes it as a 128x128 PPM (tools/build_all.py makes the PNG).
//
//   shot_host OUT.ppm [SECONDS]
//
// plays SECONDS of game (default 12) and prints "hitboxes N": the most hit
// boxes a frame used (build it with a big MAX_HIT_BOX_COUNT to see the real
// need).
//
// The game is linked in by tools/build_all.py (shot_select.c calls its add
// function).
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cglp.h"
#include "textPattern.h"

#define PANEL 128
static uint8_t fb[PANEL][PANEL];
static uint8_t best[PANEL][PANEL];
static uint8_t pending[PANEL][PANEL];
static int pendingScore = -1;
// 16 crisp colours (15 and the border), then the title band's background
// and text (BAND_BG, BAND_FG): the CHGame menu's red and cream, which stand
// out on light and dark games alike (and are among the colours a menu
// picture may use freely).
static unsigned char pal[18][3];
#define BAND_BG 16
#define BAND_FG 17
static int viewPxW, viewPxH, offX, offY;
static float scale = 1;
static int clipX0, clipY0, clipX1, clipY1;

static int toX(float x) { return offX + (int)floorf(x * scale); }
static int toY(float y) { return offY + (int)floorf(y * scale); }

static void fill(int x, int y, int w, int h, int c) {
  int x1 = x + w, y1 = y + h;
  if (x < clipX0) x = clipX0;
  if (y < clipY0) y = clipY0;
  if (x1 > clipX1) x1 = clipX1;
  if (y1 > clipY1) y1 = clipY1;
  for (int yy = y; yy < y1; yy++)
    for (int xx = x; xx < x1; xx++) fb[yy][xx] = (uint8_t)c;
}

void md_initView(int w, int h) {
  float sx = (float)PANEL / w, sy = (float)PANEL / h;
  float s = sx < sy ? sx : sy;
  if (s > 1) s = 1;
  scale = s;
  viewPxW = (int)(w * s);
  viewPxH = (int)(h * s);
  offX = (PANEL - viewPxW) / 2;
  offY = (PANEL - viewPxH) / 2;
}

void md_setColors(const unsigned char rgb[][3], int count) {
  for (int i = 0; i < count && i < 15; i++) memcpy(pal[i], rgb[i], 3);
}

void md_clearScreen(unsigned char r, unsigned char g, unsigned char b) {
  pal[15][0] = r;
  pal[15][1] = g;
  pal[15][2] = b;
  clipX0 = clipY0 = 0;
  clipX1 = clipY1 = PANEL;
  fill(0, 0, PANEL, PANEL, 15);
  clipX0 = offX;
  clipY0 = offY;
  clipX1 = offX + viewPxW;
  clipY1 = offY + viewPxH;
}

void md_clearView(int c) { fill(offX, offY, viewPxW, viewPxH, c); }

void md_drawRect(float x, float y, float w, float h, int c) {
  int x0 = toX(x), y0 = toY(y), x1 = toX(x + w), y1 = toY(y + h);
  if (x1 <= x0) x1 = x0 + 1;
  if (y1 <= y0) y1 = y0 + 1;
  fill(x0, y0, x1 - x0, y1 - y0, c);
}

void md_drawCharacter(const uint8_t grid[CHARACTER_HEIGHT][MD_GRID_STRIDE],
                      float x, float y) {
  int ex[CHARACTER_WIDTH + 1], ey[CHARACTER_HEIGHT + 1];
  for (int i = 0; i <= CHARACTER_WIDTH; i++) ex[i] = toX(x + i);
  for (int i = 0; i <= CHARACTER_HEIGHT; i++) ey[i] = toY(y + i);
  for (int yy = 0; yy < CHARACTER_HEIGHT; yy++) {
    for (int xx = 0; xx < CHARACTER_WIDTH; xx++) {
      int b = grid[yy][xx >> 1];
      int c = (xx & 1) ? b >> 4 : b & 15;
      if (c == MD_TRANSPARENT) continue;
      int w = ex[xx + 1] - ex[xx], h = ey[yy + 1] - ey[yy];
      if (w > 0 && h > 0) fill(ex[xx], ey[yy], w, h, c);
    }
  }
}

void md_consoleLog(char *msg) { (void)msg; }
static uint32_t seedCounter = 12345;
uint32_t md_randomSeed(void) { return seedCounter += 7919; }
void md_setSoundEffect(int type, const SoundStep *steps, int count) {}
void md_playSoundEffect(int type) {}
void md_setBgm(const uint8_t *notes, int count, int unitMs) {}
void md_playBgm(int isPlaying) {}
void md_setSoundEnabled(int isEnabled) {}
int md_loadHiScore(void) { return 0; }
void md_saveHiScore(int hiScore) {}

// The busiest frame: the most pixels that are not the view's background.
static int activity(void) {
  int n = 0;
  for (int y = offY; y < offY + viewPxH; y++)
    for (int x = offX; x < offX + viewPxW; x++) n += fb[y][x] != WHITE;
  return n;
}

static void titleBand(const char *title) {
  int len = (int)strlen(title);
  int maxChars = PANEL / 6;
  if (len > maxChars) len = maxChars;
  int bandH = 9;
  for (int y = 0; y < bandH; y++)
    for (int x = 0; x < PANEL; x++) best[y][x] = BAND_BG;
  int x0 = (PANEL - len * 6) / 2;
  for (int i = 0; i < len; i++) {
    int ch = (unsigned char)title[i];
    if (ch < '!' || ch > '~') continue;
    const uint8_t *bits = textPatternBits[ch - '!'];
    for (int gy = 0; gy < CHARACTER_HEIGHT; gy++)
      for (int gx = 0; gx < CHARACTER_WIDTH; gx++)
        if ((bits[gy] >> gx) & 1) best[1 + gy][x0 + i * 6 + gx] = BAND_FG;
  }
}

extern int cglpHitBoxPeak;

int main(int argc, char **argv) {
  if (argc < 2) {
    fprintf(stderr, "usage: shot_host OUT.ppm [SECONDS]\n");
    return 2;
  }
  int playSeconds = argc > 2 ? atoi(argv[2]) : 12;
  initGame();
  Game g = getGame(currentGameIndex);
  int bestScore = -1;
  int playTicks = 0;
  for (int frame = 0; frame < 60 * (playSeconds + 20) && playTicks < 60 * playSeconds;
       frame++) {
    // Title for half a second, then a press to start; in play, a rhythm
    // of holds and taps with the D-pad swinging, so most games do things.
    int t = frame;
    bool a = (t == 30) || (t > 40 && (t % 37 < 12 || t % 11 == 0));
    bool left = t > 40 && (t / 45) % 2 == 0 && t % 7 < 4;
    bool right = t > 40 && (t / 45) % 2 == 1 && t % 7 < 4;
    if (g.usesMouse) {
      setMousePos(50 + 30 * sinf(t * 0.05f), 50 + 30 * cosf(t * 0.04f));
      left = right = false;
    }
    setButtonState(left, right, false, false, false, a);
    // A restart clears isInGameOver in a frame that still shows GAME OVER.
    bool wasGameOver = isInGameOver;
    updateFrame();
    // The frame where gameOver() is called already says GAME OVER, but
    // isInGameOver only turns true on the next: a frame is kept once the
    // frame after it is still in play.
    if (pendingScore >= 0 && !isInGameOver) {
      bestScore = pendingScore;
      memcpy(best, pending, sizeof(fb));
    }
    pendingScore = -1;
    if (t > 40 && !isInGameOver && !wasGameOver) {
      playTicks++;
      if (playTicks >= 45 && playTicks % 5 == 0) {
        int s = activity();
        if (s > bestScore) {
          pendingScore = s;
          memcpy(pending, fb, sizeof(fb));
        }
      }
    }
  }
  if (getenv("SHOT_DEBUG")) fprintf(stderr, "best %d playTicks %d\n", bestScore, playTicks);
  if (bestScore < 0) memcpy(best, fb, sizeof(fb));
  pal[BAND_BG][0] = 0xD6; pal[BAND_BG][1] = 0x20; pal[BAND_BG][2] = 0x20;
  pal[BAND_FG][0] = 0xFF; pal[BAND_FG][1] = 0xF4; pal[BAND_FG][2] = 0xD6;
  titleBand(g.title);
  FILE *f = fopen(argv[1], "wb");
  if (!f) return 1;
  fprintf(f, "P6\n%d %d\n255\n", PANEL, PANEL);
  for (int y = 0; y < PANEL; y++)
    for (int x = 0; x < PANEL; x++) fwrite(pal[best[y][x]], 1, 3, f);
  fclose(f);
  printf("hitboxes %d\n", cglpHitBoxPeak);
  return 0;
}
