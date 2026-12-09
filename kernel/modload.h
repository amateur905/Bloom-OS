#pragma once

#include <stdint.h>
#include "blm.h"
#include "modules.h"

#define MOD_STATE_DATA     0
#define MOD_STATE_INVALID  1
#define MOD_STATE_READY    2
#define MOD_STATE_RUNNING  3
#define MOD_STATE_FAILED   4

typedef struct {
    uint32_t    State;
    uint32_t    Kind;
    char        Name[32];
    char        Info[48];
    uint64_t    LoadBase;
    uint32_t    LoadPages;
    int         Result;
    const char *Error;
} MOD_STATE;

void ModLoadInit(void);
void ModLoadConsoleUp(void);
void ModLoadDrivers(void);
const MOD_STATE *ModStateOf(int Index);
const char *ModStateText(const MOD_STATE *S);
int ModRunProgram(const char *Name, int Argc, char **Argv, int *Result);

#define MODFILE_OK          0
#define MODFILE_NOTFOUND   -1
#define MODFILE_NOTFILE    -2
#define MODFILE_READ       -3
#define MODFILE_INVALID    -4
#define MODFILE_WRONGKIND  -5
#define MODFILE_MEMORY     -6
#define MODFILE_LOADED     -7
#define MODFILE_STARTFAIL  -8

int ModRunFile(const char *Path, int Argc, char **Argv, int *Result);
int ModLoadDriverFile(const char *Path, int *Result);
const char *ModFileError(void);
int ModFileDriverCount(void);
const char *ModFileDriverName(int Index);
