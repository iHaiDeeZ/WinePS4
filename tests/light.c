/* Host test of light mode (v01.62): port/include/ps4_light.h's decisions with the figures of a console's log (Steam
 * installing Bully's DirectX and Visual C++ on v01.61), and port/ps4_spawn_desk.c's own functions for it, taken from
 * the source, with a table of processes here in place of the PS4's. From the repository root:
 * sed -n '/^\/\* --- a helper less/,/^\/\* Has the PS4 start argv/p' port/ps4_spawn_desk.c | sed '$d' > /tmp/light-source.h
 * clang -O1 -g -Wall -fsanitize=address,undefined -Iport/include -DSOURCE='"/tmp/light-source.h"' tests/light.c \
 *     -o /tmp/wineps4-light -lpthread && /tmp/wineps4-light */
#include <errno.h>
#include <signal.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>

#include "ps4_light.h"

static int failed, checks;
#define ok( cond, what ) do { checks++; if (!(cond)) { failed++; printf( "FAILED line %d: %s\n", __LINE__, what ); } } while (0)

/* --- the PS4 and the desktop, here ------------------------------------------------------------- */

struct local_stats { uint64_t memory, flexible; };
static pthread_mutex_t locals_lock = PTHREAD_MUTEX_INITIALIZER;
static struct { int local_id, pid, held; long started; char image[260]; struct local_stats stats; } locals[48];
static int local_count;
static uint64_t flexible_free, direct_free, direct_run;
static int presents[1000], notices, kills, last_killed;

static uint64_t outside_pool = ~0ull;
static int sceKernelAvailableFlexibleMemorySize( size_t *size ) { *size = flexible_free; return 0; }
static unsigned long long ps4_vm_direct_total_free( void ) { return direct_free; }
static unsigned long long ps4_vm_direct_run( void ) { return direct_run; }
static int ps4_shell_presents( int pid ) { return __atomic_load_n( &presents[pid], __ATOMIC_SEQ_CST ); }
static void ps4_shell_notice( const char *text ) { (void)text; __atomic_add_fetch( &notices, 1, __ATOMIC_SEQ_CST ); }
static void ps4_thread_register( void ) {}
static void ps4_thread_name( const char *name ) { (void)name; }

static void ps4_local_kill( int pid )
{
    int i;
    pthread_mutex_lock( &locals_lock );
    kills++;
    last_killed = pid;
    for (i = 0; i < local_count; i++)
        if (locals[i].pid == pid)
        {
            flexible_free += locals[i].stats.flexible;
            direct_free += locals[i].stats.memory;
            locals[i] = locals[--local_count];
            break;
        }
    pthread_mutex_unlock( &locals_lock );
}

static const char *image_name( const char *image )
{
    const char *name = image, *p;
    for (p = image; *p; p++) if (*p == '\\' || *p == '/') name = p + 1;
    return name;
}
static int is( const char *image, const char *const *list )
{
    for (; *list; list++) if (!strcasecmp( image_name( image ), *list )) return 1;
    return 0;
}
static int background_program( const char *image )
{
    static const char *const l[] = { "msiexec.exe", "conhost.exe", "services.exe", "steamservice.exe", NULL };
    return is( image, l );
}
int ps4_is_web_helper( const char *image )
{
    static const char *const l[] = { "steamwebhelper.exe", "epicwebhelper.exe", "msedgewebview2.exe", NULL };
    return is( image, l );
}
int ps4_is_game_image( const char *image )
{
    static const char *const l[] = { "Bully.exe", "GTAIV.exe", NULL };
    return is( image, l );
}

static int fake_kill( int pid, int sig );
#define kill fake_kill
#include SOURCE
#undef kill
static int fake_kill( int pid, int sig ) { (void)sig; ps4_local_kill( pid ); outside_pool = ~0ull; return 0; }

static int add( int id, int pid, const char *image, int flexible, int memory, long age )
{
    const int i = local_count;
    pthread_mutex_lock( &locals_lock );
    memset( &locals[i], 0, sizeof(locals[i]) );
    locals[i].local_id = id;
    locals[i].pid = pid;
    snprintf( locals[i].image, sizeof(locals[i].image), "%s", image );
    locals[i].stats.flexible = PS4_LIGHT_MIB( flexible );
    locals[i].stats.memory = PS4_LIGHT_MIB( memory );
    locals[i].started = now_s() - age;
    local_count++;
    pthread_mutex_unlock( &locals_lock );
    return pid;
}
static int there( int pid )
{
    int i, found = 0;
    pthread_mutex_lock( &locals_lock );
    for (i = 0; i < local_count; i++) found |= locals[i].pid == pid;
    pthread_mutex_unlock( &locals_lock );
    return found;
}
static void memory( int flexible, int total, int run )
{
    flexible_free = PS4_LIGHT_MIB( flexible );
    direct_free = PS4_LIGHT_MIB( total );
    direct_run = PS4_LIGHT_MIB( run );
}
/* until cond, 8 s at most */
#define wait_for( cond ) do { int n_; for (n_ = 0; n_ < 160 && !(cond); n_++) usleep( 50000 ); } while (0)

#define STEAM "C:\\Program Files (x86)\\Steam\\steam.exe"
#define WEB   "C:\\Program Files (x86)\\Steam\\bin\\cef\\cef.win64\\steamwebhelper.exe"

int main( void )
{
    struct ps4_light_room log = { PS4_LIGHT_MIB( 513 ), PS4_LIGHT_MIB( 1969 ), PS4_LIGHT_MIB( 570 ), 4 };
    pthread_t thread;
    int held;

    /* v01.61 at 2096 s: 1969 MiB free, the largest run 570: Steam's window went outside the 7 and never started */
    ok( !ps4_light_outside_first( PS4_LIGHT_WEB, 0, &log ), "a whole window goes among the 7" );
    ok( ps4_light_outside_first( PS4_LIGHT_WEB, 1, &log ), "a held one waits outside" );
    ok( !ps4_light_outside_first( PS4_LIGHT_GAME, 0, &log ), "a game never goes outside for memory" );
    ok( !ps4_light_outside_first( PS4_LIGHT_OTHER, 0, &log ), "an installer among the 7 with 1969 MiB free" );
    ok( ps4_light_outside_first( PS4_LIGHT_BACKGROUND, 0, &log ), "Windows' background programs outside" );
    log.total = PS4_LIGHT_MIB( 500 );
    ok( ps4_light_outside_first( PS4_LIGHT_OTHER, 0, &log ), "a small program outside when the memory is gone" );
    ok( !ps4_light_outside_first( PS4_LIGHT_GAME, 0, &log ), "a game not even then" );

    log = (struct ps4_light_room){ PS4_LIGHT_MIB( 700 ), PS4_LIGHT_MIB( 3000 ), PS4_LIGHT_MIB( 3000 ), 2 };
    ok( !ps4_light_hold( 0, -1, &log ), "Steam's first window goes on" );
    ok( ps4_light_hold( 1, -1, &log ), "held while a game runs" );
    ok( !ps4_light_hold( 0, 1, &log ), "back at once with room" );
    log.flexible = PS4_LIGHT_MIB( 420 );  /* (2740 s: DXSETUP and its steps beside it; it was ended 3 times in 100 s) */
    ok( ps4_light_hold( 0, 5, &log ), "held without flexible memory for a whole one" );
    ok( !ps4_light_hold( 0, PS4_LIGHT_HOLD_SECONDS, &log ), "not for ever" );
    log.places = 7;
    ok( ps4_light_hold( 0, PS4_LIGHT_HOLD_SECONDS, &log ), "nowhere to go on" );
    log = (struct ps4_light_room){ PS4_LIGHT_MIB( 700 ), PS4_LIGHT_MIB( 3000 ), PS4_LIGHT_MIB( 3000 ), 6 };
    ok( ps4_light_hold( 0, 5, &log ), "the last place is an installer's" );

    /* v01.62 beside DirectX's setup: the window went on with 570 MiB free, grew from 197 to 389, and at 228 s infinst.exe
     * started with about 170 left: everything stood at 100 MiB, over the guard's 96 */
    log = (struct ps4_light_room){ PS4_LIGHT_MIB( 570 ), PS4_LIGHT_MIB( 2600 ), PS4_LIGHT_MIB( 1456 ), 4 };
    ok( ps4_light_hold( 0, 3, &log ), "held beside DXSETUP" );
    log.flexible = PS4_LIGHT_MIB( 650 ), log.places = 2;
    ok( !ps4_light_hold( 0, 3, &log ), "back when it is done" );
    log = (struct ps4_light_room){ PS4_LIGHT_MIB( 171 ), PS4_LIGHT_MIB( 1648 ), PS4_LIGHT_MIB( 1456 ), 5 };
    ok( ps4_light_end_window_first( PS4_LIGHT_OTHER, &log ), "ended before the step starts" );
    ok( !ps4_light_end_window_first( PS4_LIGHT_WEB, &log ) && !ps4_light_end_window_first( PS4_LIGHT_BACKGROUND, &log ), "not for those" );
    log.flexible = PS4_LIGHT_MIB( 373 );
    ok( !ps4_light_end_window_first( PS4_LIGHT_OTHER, &log ), "not with 373 MiB free" );
    ok( ps4_light_guard_ends( 1, PS4_LIGHT_MIB( 100 ) ) && ps4_light_guard_ends( 1, PS4_LIGHT_MIB( 102 ) ), "the guard at 100 MiB" );
    ok( !ps4_light_guard_ends( 0, PS4_LIGHT_MIB( 100 ) ) && ps4_light_guard_ends( 0, PS4_LIGHT_MIB( 95 ) ), "a game's own web view as before" );

    /* the functions: the switch */
    ok( light_mode(), "on by itself" );
    setenv( "WINEPS4_LIGHT_MODE", "0", 1 );
    ok( !light_mode(), "off" );
    unsetenv( "WINEPS4_LIGHT_MODE" );
    setenv( "WINEPS4_WEB_HELPER_WAIT", "0", 1 );
    ok( !light_mode(), "off with the windows' waiting" );
    unsetenv( "WINEPS4_WEB_HELPER_WAIT" );

    /* the Visual C++ setup at 2909 s: explorer, Steam, its window and 4 steps of the setup; msiexec was the 8th */
    memory( 300, 1960, 762 );
    add( 1, 432, "explorer.exe", 47, 60, 2900 );
    add( 2, 443, STEAM, 108, 300, 2300 );
    add( 3, 575, WEB, 240, 500, 10 );
    add( 4, 510, "conhost.exe", 40, 50, 270 );
    add( 5, 574, "vcredist_x86.exe", 69, 64, 14 );
    add( 6, 576, "VCREDI~3.EXE", 69, 64, 7 );
    add( 7, 577, "C:\\windows\\system32\\msiexec.exe", 60, 64, 6 );
    ok( end_window( "test", 1 ) == 575 && !there( 575 ), "its window gives its place" );
    ok( !end_window( "test", 1 ), "there is no other" );
    held = 0;
    ok( light_place( WEB, &held ) == 1 && held, "Steam's next one is held" );
    ok( window_ended >= 0, "the hold goes on" );
    held = 0;
    ok( light_place( "C:\\Games\\msedgewebview2.exe", &held ) == 0 && !held, "a game's own web view isn't" );

    /* the light mode's thread: a held window beside a setup, then the setup ends */
    add( -1, 578, WEB, 47, 10, 0 );
    locals[local_count - 1].held = 1;
    ok( !pthread_create( &thread, NULL, light_thread, NULL ), "thread" );
    usleep( 1300000 );
    ok( there( 578 ), "it waits while the setup runs" );
    ps4_local_kill( 574 ), ps4_local_kill( 576 ), ps4_local_kill( 577 ), ps4_local_kill( 510 );
    memory( 700, 2200, 762 );
    wait_for( !there( 578 ) );
    ok( !there( 578 ), "ended once there is room: Steam starts one that goes on" );
    held = 0;
    ok( light_place( WEB, &held ) == 0 && !held && window_ended == -1, "and that one goes on" );

    /* a game: its window ends when it has shown frames, not before */
    add( 3, 579, WEB, 285, 1000, 60 );
    add( 4, 600, "C:\\Steam\\steamapps\\common\\Bully\\Bully.exe", 119, 700, 10 );
    memory( 269, 546, 58 );
    notices = 0;
    usleep( 1300000 );
    ok( there( 579 ), "no frames yet: Steam may still be starting it" );
    __atomic_store_n( &presents[600], 1, __ATOMIC_SEQ_CST );
    wait_for( !there( 579 ) );
    ok( !there( 579 ) && direct_free == PS4_LIGHT_MIB( 1546 ), "the game has the window's 1000 MiB" );
    wait_for( notices );
    ok( notices == 1, "told once" );
    ok( light_game == 600, "the game" );
    held = 0;
    ok( light_place( WEB, &held ) == 1 && held, "held while it runs" );
    add( -1, 580, WEB, 47, 10, 0 );
    locals[local_count - 1].held = 1;
    memory( 700, 3000, 2000 );
    usleep( 1300000 );
    ok( there( 580 ), "with all the memory free too" );
    ps4_local_kill( 600 );
    wait_for( !there( 580 ) );
    ok( !there( 580 ) && !light_game, "the game ended: back" );

    /* a launcher that ended leaves none behind */
    usleep( 2200000 );
    __atomic_store_n( &window_ended, now_s(), __ATOMIC_SEQ_CST );
    memory( 200, 500, 100 );
    add( -1, 581, WEB, 47, 10, 0 );
    locals[local_count - 1].held = 1;
    usleep( 1200000 );
    ok( there( 581 ), "it waits for Steam's memory" );
    ps4_local_kill( 443 );
    wait_for( !there( 581 ) );
    ok( !there( 581 ), "Steam is gone, and so is it" );

    /* a game that starts with little left */
    add( 2, 700, STEAM, 108, 300, 100 );
    add( 3, 701, WEB, 285, 900, 60 );
    memory( 300, 900, 400 );
    held = 0;
    ok( light_place( "C:\\Steam\\Bully.exe", &held ) == 0 && !held && !there( 701 ), "room before it starts" );

    /* an installer's step with little flexible memory left (v01.62's freeze) */
    add( 4, 702, WEB, 389, 900, 40 );
    memory( 171, 1648, 1456 );
    held = 0;
    ok( light_place( "C:\\Temp\\infinst.exe", &held ) == 0 && !there( 702 ) && flexible_free == PS4_LIGHT_MIB( 560 ), "room for the step" );
    held = 0;
    ok( light_place( WEB, &held ) == 1 && held, "and the next window waits" );

    /* the PS4's own memory (v01.62: 104 MiB for good, v01.63: 120; v01.61's installer went through with 162) */
    {
        char name[260];
        pthread_t guard;

        ok( PS4_LIGHT_MIB( 120 ) < PS4_LIGHT_POOL_LOW && PS4_LIGHT_MIB( 162 ) >= PS4_LIGHT_POOL_LOW, "low" );
        ok( PS4_LIGHT_POOL_START - PS4_LIGHT_MIB( 134 ) > PS4_LIGHT_MIB( 160 ), "a new one leaves enough" );
        local_count = 0;
        add( -1, 801, "services.exe", 0, 60, 90 );
        add( -1, 802, "winedevice.exe", 0, 82, 90 );
        add( -1, 803, "rpcss.exe", 0, 53, 90 );
        ok( !pool_victim( name, sizeof(name) ), "never Windows itself" );
        add( -1, 804, "C:\\Steam\\bin\\SteamService.exe", 0, 64, 60 );
        add( 3, 805, "conhost.exe", 0, 44, 30 );
        ok( pool_victim( name, sizeof(name) ) == 804, "not one among the 7" );
        add( -1, 806, "conhost.exe", 0, 44, 30 );
        ok( pool_victim( name, sizeof(name) ) == 806, "a console's host first" );
        __atomic_store_n( &outside_pool, PS4_LIGHT_MIB( 162 ), __ATOMIC_SEQ_CST );
        ok( !pthread_create( &guard, NULL, pool_guard, NULL ), "thread" );
        usleep( 3000000 );
        ok( there( 806 ), "nothing ends with 162 MiB" );
        __atomic_store_n( &outside_pool, PS4_LIGHT_MIB( 120 ), __ATOMIC_SEQ_CST );
        wait_for( !there( 806 ) );
        ok( !there( 806 ) && there( 804 ) && there( 801 ) && there( 802 ) && there( 803 ), "one ends with 120" );
    }

    printf( "%d checks, %d failed\n", checks, failed );
    return failed != 0;
}
