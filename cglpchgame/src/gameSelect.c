// CHGame port: one game per binary. gameSelect.h, written by
// tools/build_all.py (or by hand), names the game's add function, and only
// that game's source file is in this folder.
#include "cglp.h"
#include "gameSelect.h"

void CGLP_ADD_GAME(void);

void addGames() { CGLP_ADD_GAME(); }
