/* WinePS4's desktop (shell/): what the port (port/ps4_main.c) calls, and what the desktop calls in
 * the port. The desktop process runs the desktop and wineserver; every Windows program is a process
 * of its own (/app0/wineps4.bin), its output shown in the desktop's Terminal. */
#ifndef WINEPS4_SHELL_H
#define WINEPS4_SHELL_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The desktop, until the user leaves the app */
void ps4_shell_run( const char *unused );

/* From the port: programs' output (also in wine.log), the setup's progress (NULL: done), a program
 * process's end, and a program to start (launch.txt, run.txt) */
void ps4_shell_output( const char *text, size_t len );
void ps4_shell_status( const char *text );
void ps4_shell_program_exited( int pid, int code );
void ps4_shell_launch( char **args );
/* a message for the user, shown like a program's end (the PS4 refused another process) */
void ps4_shell_notice( const char *text );
/* whether a program process's display driver has reached the desktop (explorer.exe's: the Windows
 * desktop is made) */
int ps4_shell_display_connected( int pid );

/* From the desktop, in the port: whether wineserver is up, and starting a program (its Unix path or
 * Windows command line, then its arguments, NULL-ended): its pid, or -1 (errno EAGAIN: not ready) */
int ps4_wine_ready( void );
int ps4_launch_program( char *const args[] );
/* (v01.23) the same, with KEY=VALUE strings (NULL-ended) in its environment over the desktop's */
int ps4_launch_program_env( char *const args[], char *const env[] );
/* (v01.65) the same with env as its whole environment: from a thread, while the desktop's own may change */
int ps4_launch_program_whole( char *const args[], char *const env[] );
/* ends every program process, before the desktop exits or restarts */
void ps4_end_programs( void );
/* the mixer programs' sound streams come to (port/ps4_audio_desk.c), started with the desktop */
void ps4_audio_start( void );
/* the freeze report (port/ps4_main.c): the desktop's loop says it went round; a thread of the
 * desktop's joins the report's thread stacks (port/ps4_wine_port.c) */
void ps4_desktop_beat( void );
/* (v01.65) a step of the desktop's start, in start.log (port/ps4_main.c); "first picture" is the last */
void ps4_start_step( const char *step );
void ps4_thread_register( void );
void ps4_thread_name( const char *name );  /* (port/ps4_kstate.c: the kernel's view of the threads) */
/* what the desktop's loop does now, for the freeze report (port/ps4_kstate.c) */
void ps4_desktop_phase( const char *phase );
/* a line straight into wine.log (with its time), never waiting for the programs' pipe */
void ps4_log_line( const char *text );
/* the memory the processes outside the PS4's 7 share, free, as one of them last said (~0: none said) */
unsigned long long ps4_outside_pool( void );
/* ps4-kit's: "heap N of M MiB filled (+ overflow ...)" for this process, without taking a lock */
void ps4rt_heap_report( char *out, size_t size );

/* Task Manager: the program processes running (local processes: port/ps4_spawn_desk.c), with what
 * each last said of itself (every second), and ending one */
struct ps4_process_info
{
    int pid;
    char image[260];            /* the program: a Windows path (C:\...) or one of the console's */
    double cpu_seconds;         /* its CPU time so far */
    unsigned long long memory;  /* what Wine has mapped for it */
    unsigned long long flexible, shared;  /* its flexible and shared mappings (port/ps4_kstate.c) */
    int outside;                /* started outside the PS4's 7 local processes (port/ps4_spawn_desk.c) */
    int controller;             /* it opened a game controller (XInput, DirectInput, HID) */
};
int ps4_process_list( struct ps4_process_info *list, int max );
void ps4_local_kill( int pid );
/* the desktop process's own (it runs wineserver too) */
unsigned long long ps4_vm_backed_bytes( void );

/* A program to start at the next start of the app (written by older versions; read and removed) */
#define WINEPS4_LAUNCH_FILE "/data/WinePS4/launch.txt"

#ifdef __cplusplus
}
#endif

#endif
