#ifndef TEXT_PATTERN_H
#define TEXT_PATTERN_H

#ifdef __cplusplus
#define EXTERNC extern "C"
#else
#define EXTERNC extern
#endif

#include "cglp.h"

#include <stdint.h>

EXTERNC const uint8_t textPatternBits[TEXT_PATTERN_COUNT][CHARACTER_HEIGHT];

#endif
