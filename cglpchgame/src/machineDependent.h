#ifndef MACHINE_DEPENDENT_H
#define MACHINE_DEPENDENT_H

// CHGame port: the platform layer works in palette indices, not RGB. The
// screen is a 4 bpp framebuffer whose 16 palette entries are the 15 crisp
// colours (WHITE .. LIGHT_BLACK, so a crisp colour index is its palette
// index) and entry 15, the colour around the view (md_clearScreen).

#ifdef __cplusplus
#define EXTERNC extern "C"
#else
#define EXTERNC extern
#endif

#include <stdint.h>

#define CHARACTER_WIDTH 6
#define CHARACTER_HEIGHT 6

// A character's pixels: 6 rows of 3 bytes, two pixels a byte (the even
// column in the low nibble), each a palette index; MD_TRANSPARENT is a
// pixel that is not drawn.
#define MD_TRANSPARENT 15
#define MD_GRID_STRIDE ((CHARACTER_WIDTH + 1) / 2)

EXTERNC void md_drawRect(float x, float y, float w, float h, int colorIndex);
EXTERNC void md_drawCharacter(
    const uint8_t grid[CHARACTER_HEIGHT][MD_GRID_STRIDE], float x, float y);
EXTERNC void md_clearView(int colorIndex);
EXTERNC void md_clearScreen(unsigned char r, unsigned char g, unsigned char b);
EXTERNC void md_initView(int w, int h);
EXTERNC void md_setColors(const unsigned char rgb[][3], int count);
EXTERNC void md_consoleLog(char *msg);
EXTERNC uint32_t md_randomSeed(void);

// Sound: the library builds its effects and its background music once per
// game (sound.c) and the platform plays them.
typedef struct {
  uint8_t hz;     // pitch in 20 Hz units, 0 = rest (CHGame audio::Step)
  uint8_t endHz;  // always 0 here
  uint8_t ms;     // length in 2 ms units
} SoundStep;

EXTERNC void md_setSoundEffect(int type, const SoundStep *steps, int count);
EXTERNC void md_playSoundEffect(int type);
// MIDI note, length pairs; note 0 is a rest.
EXTERNC void md_setBgm(const uint8_t *notes, int count, int unitMs);
EXTERNC void md_playBgm(int isPlaying);
EXTERNC void md_setSoundEnabled(int isEnabled);

// Hi-score persistence (one game per binary).
EXTERNC int md_loadHiScore(void);
EXTERNC void md_saveHiScore(int hiScore);

#endif
