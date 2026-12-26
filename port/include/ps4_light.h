/* WinePS4 (v01.62): light mode's decisions, apart from the PS4's calls so that tests/light.c can check them.
 *
 * Steam is two programs here: steam.exe, which games need, and steamwebhelper.exe, its window (a whole browser:
 * 250-390 MiB of the memory the app's processes share, about 1 GiB of Windows' memory, and one of the 7 processes
 * the PS4 runs). While a game runs, or an installer needs its memory or its place, the window is ended and what
 * its launcher starts in its place is held: it waits before it loads anything, and the desktop ends it once there
 * is room, so that the launcher starts one that goes on. (port/ps4_spawn_desk.c, Wine's dlls/ntdll/unix/server.c.) */
#ifndef PS4_LIGHT_H
#define PS4_LIGHT_H

#define PS4_LIGHT_MIB( n ) ((unsigned long long)(n) << 20)

/* The memory guard ends a launcher's window under this much free flexible memory, another web helper under
 * PS4_LIGHT_GUARD_OTHER. It was 96 MiB for all: Steam's window, steam.exe and DirectX's setup stood still for minutes
 * with 100 MiB free (v01.62), and nothing ended the window. */
#define PS4_LIGHT_GUARD        PS4_LIGHT_MIB( 128 )
#define PS4_LIGHT_GUARD_OTHER  PS4_LIGHT_MIB( 96 )
/* what one step of an installer takes of it as it starts (69-73 MiB) */
#define PS4_LIGHT_STEP         PS4_LIGHT_MIB( 80 )
/* what a launcher's window takes when it is whole, beside what the guard keeps free and an installer's next step
 * (v01.63; it went on with 570 MiB free beside DirectX's setup, and grew to 389) */
#define PS4_LIGHT_WEB_FLEXIBLE (PS4_LIGHT_MIB( 390 ) + PS4_LIGHT_GUARD + PS4_LIGHT_STEP)
#define PS4_LIGHT_WEB_DIRECT   PS4_LIGHT_MIB( 900 + 512 )
/* a place of the 7 stays free beside it, for the next step of an installer */
#define PS4_LIGHT_WEB_PLACES   5
/* not longer than this for memory or places alone: Steam's window would never come back beside big programs */
#define PS4_LIGHT_HOLD_SECONDS 180
/* a program that shows frames is taken for a running game after this long */
#define PS4_LIGHT_GAME_SECONDS 4

/* a new process among the 7: its C library's heap takes 64 MiB in one run, and Windows' memory comes in runs of
 * 64 MiB while more than the app's reserve is free in all */
#define PS4_LIGHT_LOCAL_RUN   PS4_LIGHT_MIB( 128 )
#define PS4_LIGHT_LOCAL_TOTAL PS4_LIGHT_MIB( 256 + 384 )
/* and a game, or a program that isn't Windows' own, does better with a launcher's window's memory */
#define PS4_LIGHT_GAME_TOTAL  PS4_LIGHT_MIB( 256 + 1280 )

enum ps4_light_kind { PS4_LIGHT_BACKGROUND, PS4_LIGHT_WEB, PS4_LIGHT_GAME, PS4_LIGHT_OTHER };

struct ps4_light_room
{
    unsigned long long flexible;  /* free, of the memory the app's processes share */
    unsigned long long total;     /* the app's free direct memory, all of it */
    unsigned long long run;       /* its largest run */
    int places;                   /* how many of the 7 are taken */
};

/* Whether a new process is tried outside the PS4's 7 first. One outside may back about 60 MiB of Windows' memory
 * and no more: Windows' background programs live there, a held window waits there. A game or a launcher's window
 * can't: steamwebhelper.exe was put there 51 times in a row in v01.61, as the largest run of the app's memory was
 * short with 1969 MiB free in all, and ended each time at its first DLL (libcef.dll, 212 MiB). */
static inline int ps4_light_outside_first( enum ps4_light_kind kind, int held, const struct ps4_light_room *room )
{
    if (kind == PS4_LIGHT_BACKGROUND || held) return 1;
    if (kind == PS4_LIGHT_WEB || kind == PS4_LIGHT_GAME) return 0;
    return room->total < PS4_LIGHT_LOCAL_TOTAL || room->run < PS4_LIGHT_LOCAL_RUN;
}

/* Whether a launcher's window is ended before the process starts: for its memory (its place: once the PS4 says
 * that 7 run) */
static inline int ps4_light_end_window_first( enum ps4_light_kind kind, const struct ps4_light_room *room )
{
    if ((kind == PS4_LIGHT_GAME || kind == PS4_LIGHT_OTHER) && room->flexible < PS4_LIGHT_GUARD + PS4_LIGHT_STEP) return 1;
    if (kind == PS4_LIGHT_GAME) return room->total < PS4_LIGHT_GAME_TOTAL || room->run < PS4_LIGHT_LOCAL_RUN;
    if (kind == PS4_LIGHT_OTHER) return room->total < PS4_LIGHT_LOCAL_TOTAL || room->run < PS4_LIGHT_LOCAL_RUN;
    return 0;
}

/* Whether a launcher's window has to wait: while a game runs; and after one was ended for room, until there is
 * room for a whole one or PS4_LIGHT_HOLD_SECONDS are over (short: seconds since that end, -1: none was). With all
 * 7 taken there is nowhere to go on, whatever the time. */
static inline int ps4_light_hold( int game, long since, const struct ps4_light_room *room )
{
    if (game) return 1;
    if (since < 0) return 0;
    if (room->places >= 7) return 1;
    if (since >= PS4_LIGHT_HOLD_SECONDS) return 0;
    return room->flexible < PS4_LIGHT_WEB_FLEXIBLE || room->total < PS4_LIGHT_WEB_DIRECT ||
           room->places > PS4_LIGHT_WEB_PLACES;
}

/* The memory the processes outside the 7 share is the PS4's own programs' too: its menu, the closing of apps. With
 * 104 and 120 MiB of it free for good (v01.62, v01.63) page faults waited for ever, Steam's window couldn't be ended,
 * and the PS4 stood; with 162 and more an installer went through (v01.61). One process there takes 100-134 MiB: a new
 * one starts with PS4_LIGHT_POOL_START free, and under PS4_LIGHT_POOL_LOW a helper is ended (v01.64). */
#define PS4_LIGHT_POOL_START PS4_LIGHT_MIB( 320 )
#define PS4_LIGHT_POOL_LOW   PS4_LIGHT_MIB( 144 )

/* Whether the memory guard ends a web helper with this much free (launcher: Steam's or Epic's window, in light mode) */
static inline int ps4_light_guard_ends( int launcher, unsigned long long flexible )
{
    return flexible < (launcher ? PS4_LIGHT_GUARD : PS4_LIGHT_GUARD_OTHER);
}

#endif /* PS4_LIGHT_H */
