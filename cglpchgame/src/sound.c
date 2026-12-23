// CHGame port of sound.c. The effects and the background music are made
// exactly as before (the same random sequence from the same seed), but as
// step tables for the CHGame buzzer: each effect becomes a list of
// (pitch, length) steps, the music a list of (MIDI note, length) pairs, and
// the platform layer plays them (md_setSoundEffect(), md_setBgm()).
#include "sound.h"

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "cglp.h"
#include "machineDependent.h"
#include "random.h"

static Random soundRandom;
static float _rnd(float low, float high) {
  return getRandom(&soundRandom, low, high);
}
static int _rndi(int low, int high) {
  return getIntRandom(&soundRandom, low, high);
}

// Lengths are counted in base notes (1/32 of a beat); the platform gets
// milliseconds.
#define BASE_NOTE_MS (60000.0f / tempo / 32)

bool isSoundEnabled = true;
bool isPlayingBgm;

// A note while an effect is being made: MIDI note, start and length in base
// notes.
typedef struct {
  int8_t midi;  // -1 ends the list
  uint8_t when;
  uint8_t duration;
} Note;

#define MAX_SOUND_EFFECT_NOTE_LENGTH 32
static Note notes[MAX_SOUND_EFFECT_NOTE_LENGTH + 1];
// One pool for all nine effects (the longest makes about 30 steps; most
// fewer than 20). An effect that does not fit is cut short.
#ifndef SOUND_STEP_POOL
#define SOUND_STEP_POOL 200
#endif
static SoundStep stepPool[SOUND_STEP_POOL];
static int stepPoolUsed;

static int clampMidi(int m) { return m < 0 ? 0 : (m > 127 ? 127 : m); }

static void addNotes(Note *ns, int count, int when, int from, int to,
                     float amplitudeFrom, float amplitudeTo) {
  float mn = from;
  float mo = (float)(to - from) / (count - 1);
  float an = amplitudeFrom;
  float ao = (float)(amplitudeTo - amplitudeFrom) / (count - 1);
  for (int i = 0; i < count; i++) {
    Note *n = &ns[i];
    n->midi = clampMidi((int)(mn + _rnd(-an, an)));
    n->duration = 1;
    n->when = when;
    mn += mo;
    an += ao;
    when++;
  }
}

static void setNote(Note *n, int midi, int when, int duration) {
  n->midi = clampMidi(midi);
  n->when = when;
  n->duration = duration;
}

static void coinSe(Note *ns) {
  int i = 0;
  int w = 0;
  int d = _rndi(4, 8);
  setNote(&ns[i], _rndi(70, 80), w, d);
  i++;
  w += d;
  d = _rndi(7, 15);
  setNote(&ns[i], _rndi(85, 95), w, d);
  i++;
  ns[i].midi = -1;
}

static void laserSe(Note *ns) {
  int i = 0;
  int w = 0;
  int d = _rndi(9, 19);
  addNotes(&ns[i], d, w, _rndi(75, 95), _rndi(45, 65), _rndi(5, 9), 0);
  i += d;
  ns[i].midi = -1;
}

static void explosionSe(Note *ns) {
  int i = 0;
  int w = 0;
  int d = _rndi(5, 12);
  addNotes(&ns[i], d, w, _rndi(70, 90), _rndi(50, 60), _rndi(5, 15),
           _rndi(15, 25));
  i++;
  w += d;
  d = _rndi(12, 20);
  addNotes(&ns[i], d, w, _rndi(50, 70), _rndi(30, 50), _rndi(15, 25),
           _rndi(5, 15));
  i += d;
  ns[i].midi = -1;
}

static void powerUpSe(Note *ns) {
  int i = 0;
  int w = 0;
  int d = _rndi(2, 5);
  addNotes(&ns[i], d, w, _rndi(75, 85), _rndi(65, 75), 0, 0);
  i += d;
  w += d;
  d = _rndi(6, 9);
  addNotes(&ns[i], d, w, _rndi(65, 75), _rndi(85, 95), 0, 0);
  i += d;
  w += d;
  d = _rndi(3, 6);
  addNotes(&ns[i], d, w, _rndi(85, 95), _rndi(75, 85), 0, 0);
  i += d;
  w += d;
  d = _rndi(6, 9);
  addNotes(&ns[i], d, w, _rndi(75, 85), _rndi(95, 105), 0, 0);
  i += d;
  ns[i].midi = -1;
}

static void hitSe(Note *ns) {
  int i = 0;
  int w = 0;
  int d = _rndi(5, 9);
  addNotes(&ns[i], d, w, _rndi(70, 80), _rndi(60, 70), _rndi(0, 10),
           _rndi(0, 10));
  i += d;
  ns[i].midi = -1;
}

static void jumpSe(Note *ns) {
  int i = 0;
  int w = 0;
  int d = _rndi(2, 5);
  setNote(&ns[i], _rndi(70, 80), w, d);
  i++;
  w += d;
  d = _rndi(9, 19);
  addNotes(&ns[i], d, w, _rndi(55, 70), _rndi(80, 95), 0, 0);
  i += d;
  ns[i].midi = -1;
}

static void selectSe(Note *ns) {
  int i = 0;
  int w = 0;
  int d = _rndi(2, 4);
  int f = _rndi(60, 90);
  setNote(&ns[i], f, w, (int)ceilf(d * 0.7f));
  i++;
  w += d;
  d = _rndi(4, 9);
  f += _rndi(-2, 5);
  setNote(&ns[i], f, w, d);
  i++;
  ns[i].midi = -1;
}

static void randomSe(Note *ns) {
  int i = 0;
  int w = 0;
  int d = _rndi(3, 15);
  addNotes(&ns[i], d, w, _rndi(30, 99), _rndi(30, 99), _rndi(0, 20),
           _rndi(0, 20));
  i += d;
  w += d;
  d = _rndi(3, 15);
  addNotes(&ns[i], d, w, _rndi(30, 99), _rndi(30, 99), _rndi(0, 20),
           _rndi(0, 20));
  i += d;
  ns[i].midi = -1;
}

static void clickSe(Note *ns) {
  int i = 0;
  int w = 0;
  int d = _rndi(2, 6);
  setNote(&ns[i], _rndi(65, 80), w, (int)ceilf(d / 2));
  i++;
  w += d;
  d = _rndi(2, 6);
  setNote(&ns[i], _rndi(70, 85), w, (int)ceilf(d / 2));
  i++;
  ns[i].midi = -1;
}

// MIDI note -> Hz without powf: the top octave (C9..B9) shifted down.
static uint8_t midiToHz20(int midi) {
  static const uint16_t TOP[12] = {8372,  8870,  9397,  9956,  10548, 11175,
                                   11840, 12544, 13290, 14080, 14917, 15804};
  int shift = 10 - midi / 12;
  int hz = shift >= 0 ? (TOP[midi % 12] + (1 << shift >> 1)) >> shift : TOP[midi % 12];
  int u = (hz + 10) / 20;
  return u < 1 ? 1 : (u > 255 ? 255 : u);
}

static uint8_t baseNotesToMs2(int count) {
  int ms2 = (int)(count * BASE_NOTE_MS / 2 + 0.5f);
  return ms2 < 1 ? 1 : (ms2 > 255 ? 255 : ms2);
}

// Notes (in start order, possibly overlapping) -> steps: a rest before a
// note that starts late, and a note cut short where the next one starts.
static void toSteps(int type) {
  SoundStep *st = &stepPool[stepPoolUsed];
  const int MAX_SOUND_EFFECT_STEPS = SOUND_STEP_POOL - stepPoolUsed;
  int n = 0;
  int cursor = 0;
  for (int i = 0; notes[i].midi >= 0 && i < MAX_SOUND_EFFECT_NOTE_LENGTH; i++) {
    Note *no = &notes[i];
    if (no->when < cursor) {
      continue;
    }
    if (no->when > cursor && n < MAX_SOUND_EFFECT_STEPS) {
      st[n].hz = 0;
      st[n].endHz = 0;
      st[n].ms = baseNotesToMs2(no->when - cursor);
      n++;
    }
    int d = no->duration;
    int next = notes[i + 1].midi >= 0 ? notes[i + 1].when : 255;
    if (next > no->when && no->when + d > next) {
      d = next - no->when;
    }
    if (d < 1) {
      d = 1;
    }
    if (n < MAX_SOUND_EFFECT_STEPS) {
      st[n].hz = midiToHz20(no->midi);
      st[n].endHz = 0;
      st[n].ms = baseNotesToMs2(d);
      n++;
    }
    cursor = no->when + d;
  }
  stepPoolUsed += n;
  md_setSoundEffect(type, st, n);
}

static void generateSoundEffect() {
  void (*gens[SOUND_EFFECT_TYPE_COUNT])(Note *) = {
      coinSe, laserSe,  explosionSe, powerUpSe, hitSe,
      jumpSe, selectSe, randomSe,    clickSe};
  stepPoolUsed = 0;
  for (int t = 0; t < SOUND_EFFECT_TYPE_COUNT; t++) {
    memset(notes, 0, sizeof(notes));
    gens[t](notes);
    toSteps(t);
  }
}

// The original drops an effect played again within the same quantum (half
// a beat) of the last; this does the same, counted in frames.
static int soundEffectPlayedTicks[SOUND_EFFECT_TYPE_COUNT];

void playSoundEffect(int type) {
  if (!isSoundEnabled || type < 0 || type >= SOUND_EFFECT_TYPE_COUNT) {
    return;
  }
  int quantum = (int)(30.0f / tempo * FPS);
  if (soundEffectPlayedTicks[type] != 0 &&
      ticks - soundEffectPlayedTicks[type] < quantum &&
      ticks >= soundEffectPlayedTicks[type]) {
    return;
  }
  soundEffectPlayedTicks[type] = ticks == 0 ? 1 : ticks;
  md_playSoundEffect(type);
}

#define MAX_BGM_NOTE_LENGTH 64
static uint8_t bgm[MAX_BGM_NOTE_LENGTH * 2];  // (MIDI note, length) pairs
static int bgmNoteLength = 32;

typedef struct {
  int8_t midiNote;
  bool isMinor;
} Chord;

static const Chord chords[][4] = {{
                                      {.midiNote = 0, .isMinor = false},
                                      {.midiNote = 0, .isMinor = false},
                                      {.midiNote = 4, .isMinor = true},
                                      {.midiNote = 9, .isMinor = true},
                                  },
                                  {
                                      {.midiNote = 5, .isMinor = false},
                                      {.midiNote = 5, .isMinor = false},
                                      {.midiNote = 2, .isMinor = true},
                                      {.midiNote = 2, .isMinor = true},
                                  },
                                  {
                                      {.midiNote = 7, .isMinor = false},
                                      {.midiNote = 7, .isMinor = false},
                                      {.midiNote = 11, .isMinor = true},
                                      {.midiNote = 11, .isMinor = true},
                                  }};

static const int8_t nextChordsIndex[][3] = {
    {0, 1, 2},
    {1, 2, 0},
    {2, 0, 0},
};

static const int8_t keys[7] = {0, 2, 3, 5, 7, 9, 10};
static const int8_t progression[2][4] = {{0, 4, 7, 11}, {0, 3, 7, 10}};

// (int8 rather than int: these live on a 2 KB stack.)
static void generateChordProgression(uint8_t midiNotes[][4], int len) {
  int key = keys[_rndi(0, 7)];
  int octave = 3;
  int chordChangeInterval = 4;
  Chord chord;
  int chordIndex;
  for (int i = 0; i < len; i++) {
    if (i % chordChangeInterval == 0) {
      if (i == 0) {
        chordIndex = _rndi(0, 2);
        chord = chords[chordIndex][_rndi(0, 4)];
      } else if (_rnd(0, 1) < 0.8f - ((i / chordChangeInterval) % 2 * 0.5f)) {
        chordIndex = nextChordsIndex[chordIndex][_rndi(0, 3)];
        chord = chords[chordIndex][_rndi(0, 4)];
      }
    }
    int pi = chord.isMinor ? 1 : 0;
    for (int j = 0; j < 4; j++) {
      midiNotes[i][j] =
          octave * 12 + 12 + key + chord.midiNote + progression[pi][j];
    }
  }
}

static void reversePattern(bool pattern[], int interval, int len, int freq) {
  bool pt[MAX_BGM_NOTE_LENGTH];
  for (int i = 0; i < interval; i++) {
    pt[i] = false;
  }
  for (int i = 0; i < freq; i++) {
    pt[_rndi(0, interval)] = true;
  }
  for (int i = 0; i < len; i++) {
    if (pt[i % interval]) {
      pattern[i] = !pattern[i];
    }
  }
}

static void createRandomPattern(bool pattern[], int len, int freq) {
  int interval = 4;
  for (int i = 0; i < len; i++) {
    pattern[i] = false;
  }
  while (interval < len) {
    reversePattern(pattern, interval, len, freq);
    interval *= 2;
  }
}

// The same melody as the original, as (note, length) pairs in slots of 8
// base notes; a rest is note 0.
static void generateBgm() {
  int noteLength = bgmNoteLength;
  uint8_t chordMidiNotes[MAX_BGM_NOTE_LENGTH][4];
  generateChordProgression(chordMidiNotes, noteLength);
  bool pattern[MAX_BGM_NOTE_LENGTH];
  createRandomPattern(pattern, noteLength, 1);
  bool continuingPattern[MAX_BGM_NOTE_LENGTH];
  for (int i = 0; i < noteLength; i++) {
    continuingPattern[i] = _rnd(0, 1) < 0.8f;
  }
  int count = 0;  // pairs
  bool hasPrevNote = false;
  for (int i = 0; i < noteLength; i++) {
    if (!pattern[i]) {
      hasPrevNote = false;
      if (count > 0 && bgm[(count - 1) * 2] == 0) {
        bgm[(count - 1) * 2 + 1]++;
      } else {
        bgm[count * 2] = 0;
        bgm[count * 2 + 1] = 1;
        count++;
      }
      continue;
    }
    if (continuingPattern[i] && hasPrevNote) {
      bgm[(count - 1) * 2 + 1]++;
      continue;
    }
    hasPrevNote = true;
    bgm[count * 2] = chordMidiNotes[i][_rndi(0, 4)];
    bgm[count * 2 + 1] = 1;
    count++;
  }
  md_setBgm(bgm, count, (int)(BASE_NOTE_MS * 8 + 0.5f));
}

static int getHashFromString(char *str) {
  int hash = 0;
  int len = strlen(str);
  for (int i = 0; i < len; i++) {
    int chr = str[i];
    hash = (hash << 5) - hash + chr;
    hash |= 0;
  }
  return hash;
}

static bool wasPlayingBgm;

void initSound(char *title, char *description, int soundSeed) {
  isPlayingBgm = false;
  wasPlayingBgm = false;
  md_playBgm(0);
  char randomSeedStr[99];
  strncpy(randomSeedStr, title, 98);
  randomSeedStr[98] = '\0';
  strncat(randomSeedStr, description, 98 - strlen(randomSeedStr));
  int seed = getHashFromString(randomSeedStr) + soundSeed;
  setRandomSeed(&soundRandom, seed);
  generateSoundEffect();
  for (int i = 0; i < SOUND_EFFECT_TYPE_COUNT; i++) {
    soundEffectPlayedTicks[i] = 0;
  }
  generateBgm();
}

void updateSound() {
  bool playing = isSoundEnabled && isPlayingBgm;
  if (playing != wasPlayingBgm) {
    md_playBgm(playing);
    wasPlayingBgm = playing;
  }
}
