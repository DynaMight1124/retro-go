#ifndef __SAVESTATE_H
#define __SAVESTATE_H

#include <nds.h>

#include "Console.hxx"

extern void dsSaveStateHandler(void);
extern bool SaveState(const char *filename);
extern bool LoadState(const char *filename);

#endif
