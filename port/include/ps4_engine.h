/* Game engines (v01.57): which one a program is made with, found from the program and its folder, and the settings
 * its games need here that a player would otherwise have to find out (port/ps4_engine.c). */
#ifndef PS4_ENGINE_H
#define PS4_ENGINE_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

enum { PS4_ENGINE_NONE, PS4_ENGINE_UNREAL, PS4_ENGINE_UNITY };

struct ps4_engine
{
    int  kind;           /* PS4_ENGINE_* */
    int  major, minor;   /* 5, 6 or 2022, 3; 0: not known */
    char version[32];    /* "5.6.1", "6000.0.59f2", "5" when only that much is known, "" */
    int  launcher;       /* a small program in an Unreal Engine game's first folder: 1: the engine's own, which starts the
                            game's with the options it got itself; 2: another one */
    int  big_stacks;     /* its threads get more than 2 MiB of stack when they ask for no size (Unreal Engine's: 12 MB) */
    int  il2cpp;         /* Unity: the game's code is native (GameAssembly.dll), not Mono's */
    int  apis[8];        /* Unity: the graphics it was built for, in the order it tries them (2: Direct3D 11, 18: 12) */
    int  api_count;      /* 0: not known */
    char program[1024];  /* the game's own program: the one asked about, or the one its launcher starts */
};

/* The engine of the program at path (a console path, or a Windows one: C:\..., Z:\...): its kind. A few small reads,
 * nothing kept; PS4_ENGINE_NONE for a program that isn't there or can't be read. */
int ps4_engine_detect( const char *path, struct ps4_engine *engine );

/* (v01.65) The DLLs in the program's own folder that Windows would load from there and Wine takes its own of instead,
 * as overrides ("dinput8=n,b;msvcp140=n,b"), "" for none: their number. Those a mod or a fan patch puts beside a game
 * (not Microsoft's own files, which some games ship and which need Windows' other parts), and the Visual C++ runtimes a
 * game brings. Only files made for the program's own kind of processor. */
int ps4_game_dlls( const char *path, char *out, size_t size );

/* "Unreal Engine 5.6.1", "Unity 6000.0.59f2 (Mono)" */
const char *ps4_engine_name( const struct ps4_engine *engine, char *out, size_t size );

/* Whether the program gets its engine's settings: Settings > Diagnostics > Settings for known game engines
 * (WINEPS4_ENGINE_DEFAULTS=0), or the same in the program's own settings or its launcher's, which go first */
int ps4_engine_on( const char *path, const struct ps4_engine *engine );

/* The engine's WINEPS4_THREAD_STACK_KB, or NULL */
const char *ps4_engine_stack_kb( const struct ps4_engine *engine );

/* The launch options to add to a program started with the command line `have` (without its settings' own [args]),
 * with spaces between; "" and 0 for none. Nothing that the command line or the program's settings decide already.
 * write: also puts the file in place that Unreal Engine 5's -d3d11 needs and that has the graphics settings for the PS4
 * (ps4_engine.c, user_engine_ini). */
int ps4_engine_args( const char *path, const struct ps4_engine *engine, const char *have, int write, char *out, size_t size );

/* (v01.61) Whether an Unreal Engine game gets graphics settings for the PS4 (WINEPS4_ENGINE_GRAPHICS): 1 yes, 0 no, -1: the
 * user has a UserEngine.ini of their own, which is left alone. Nothing is written. */
int ps4_engine_graphics( const char *path, const struct ps4_engine *engine );

/* (v01.61) A game starts whose engine's settings are off (ps4_engine_on): takes the graphics settings that another game's
 * start left in that file out of it */
void ps4_engine_off( const struct ps4_engine *engine );

/* For a program that a Windows program starts (ntdll, NtCreateUserProcess): its command line (UTF-16, len characters)
 * with those options, malloc'd and zero-terminated, or NULL when it stays as it is */
unsigned short *ps4_engine_command_line( const char *path, const unsigned short *line, unsigned int len );

#ifdef __cplusplus
}
#endif

#endif
