/* Host test of the frame rate report (port/ps4_framereport.c and the sampler's part of port/ps4_codeprof.c, the files
 * themselves) with made-up threads, samples, modules and crossings.
 *
 *   gcc -O2 -Wall -D_GNU_SOURCE -DPS4_FRAME_REPORT_PC -DPS4_FRAME_REPORT_TEST -I port/include -I <ps4-kit>/runtime \
 *       -o framereport tests/framereport.c port/ps4_codeprof.c -lpthread && ./framereport && ./framereport print |
 *       python3 scripts/frame-report.py -
 *
 * No arguments: the checks (exit 1 if one fails). "print": the blocks it made, as wine.log has them
 * (tests/framereport-table.py reads them with the script and checks its table). */
#define ps4_code_samples_next test_samples_next  /* (the report's samples are the test's) */
#include "../port/ps4_framereport.c"
#undef ps4_code_samples_next
unsigned int ps4_code_samples_next( uint64_t *cursor, struct ps4_code_sample *out, unsigned int max );  /* (ps4_codeprof.c's) */

static int failed, checks;
#define CHECK(x) do { checks++; if (!(x)) { failed++; printf( "FAILED line %d: %s\n", __LINE__, #x ); } } while (0)

int ps4_raw_sigaction( int sig, const struct sigaction *act, struct sigaction *old ) { return sigaction( sig, act, old ); }
void ps4_thread_name( const char *name ) { (void)name; }
void ps4_kit_name_thread( const char *name ) { (void)name; }
int ps4_kstate_init( const char *name ) { (void)name; return 0; }
const char *ps4_kstate_calibration( void ) { return ""; }
int ps4_kstate_read( ps4_kstate_thread_t *out, int max ) { (void)out; (void)max; return 0; }
int ps4_guard_set_look( void (*l)( const ps4_kstate_thread_t *, int, unsigned long long ) ) { (void)l; return 0; }
void ac_ps4_get_gpu_busy( uint64_t *busy, uint64_t *span ) { *busy = *span = 0; }

/* --- a program: its exe at 0x140000000 with functions of 0x100 bytes from 0x1000 (entries for all but every 8th),
 * DXVK, one of Wine's DLLs, one of the game's; Wine's Unix side at 0x800000 */
static const struct { unsigned long long base; unsigned int size, pdata; int builtin; const char *name; } dlls[] =
{
    { 0x140000000ull, 0x9000000, 0x100, 0, "Some-Game Shipping.exe" },
    { 0x180000000ull, 0x400000, 0x100, 0, "d3d11.dll" },
    { 0x170000000ull, 0x100000, 0x100, 1, "ntdll.dll" },
    { 0x190000000ull, 0x100000, 0x100, 0, "PhysX,3+x.dll" },
    { 0x1a0000000ull, 0x100000, 0, 1, "d3d9.dll" },
};
static int functions_asked;

int ps4_report_module( int i, unsigned long long *base, unsigned int *size, unsigned int pdata[2], int *builtin, char *name, unsigned int n )
{
    if (i >= (int)(sizeof(dlls) / sizeof(dlls[0]))) return 0;
    *base = dlls[i].base, *size = dlls[i].size, pdata[0] = 0x1000, pdata[1] = dlls[i].pdata, *builtin = dlls[i].builtin;
    snprintf( name, n, "%s", dlls[i].name );
    return 1;
}

int ps4_report_function( unsigned long long base, const unsigned int pdata[2], unsigned int rva, unsigned int range[2] )
{
    (void)base; (void)pdata;
    functions_asked++;
    range[0] = rva & ~0xffu, range[1] = range[0] + 0x100;
    return rva >> 8 & 7 ? 1 : 0;
}

static int unix_place( unsigned long long a, struct place *p, unsigned long long range[2] )
{
    if (a < 0x800000 || a >= 0x900000) return 0;
    range[0] = a & ~0xfffull, range[1] = range[0] + 0x1000;
    p->class = IN_UNIX;
    snprintf( p->name, sizeof(p->name), "unix+%llx", range[0] - 0x800000 );
    return 1;
}

static struct { int tid; unsigned long long key; const char *name; unsigned int count; unsigned long long ticks; } crossed[64];
static int ncrossed;
unsigned int ps4_report_crossings( int tid, void (*each)( void *, unsigned long long, const char *, unsigned int, unsigned long long ), void *arg )
{
    unsigned int total = 0;
    int i;
    for (i = 0; i < ncrossed; i++)
        if (crossed[i].tid == tid)
        {
            if (each) each( arg, crossed[i].key, crossed[i].name, crossed[i].count, crossed[i].ticks );
            total += crossed[i].count;
        }
    return total;
}
static int live_told;
void ps4_report_crossings_live( const int *tids, int count ) { (void)tids; live_told = count; }

static const struct ps4_code_sample *ring_of;
static unsigned int ring_left;
unsigned int test_samples_next( uint64_t *cursor, struct ps4_code_sample *out, unsigned int max )
{
    const unsigned int n = ring_left < max ? ring_left : max;
    (void)cursor;
    if (n && out != ring_of) memcpy( out, ring_of, n * sizeof(*out) );
    ring_left -= n;
    return n;
}

/* --- the block written, and looks */
static char text[65536];
static void run_report( unsigned int number, const struct figures *a, const struct figures *b, uint64_t *cursor,
                        struct ps4_code_sample *s )
{
    static char file[] = "/tmp/framereport-XXXXXX";
    static int fd = -1;
    const int err = dup( 2 );
    ssize_t n;

    if (fd < 0) { fd = mkstemp( file ); unlink( file ); }
    (void)!ftruncate( fd, 0 );
    lseek( fd, 0, SEEK_SET );
    fflush( stderr );
    dup2( fd, 2 );
    report( number, a, b, cursor, s );
    fflush( stderr );
    dup2( err, 2 );
    close( err );
    n = pread( fd, text, sizeof(text) - 1, 0 );
    text[n > 0 ? n : 0] = 0;
}

static ps4_kstate_thread_t T( int tid, const char *name, int stat, int core, const char *wmesg, unsigned long long run )
{
    ps4_kstate_thread_t t;
    memset( &t, 0, sizeof(t) );
    t.tid = tid, t.stat = stat, t.oncpu = core, t.runtime_us = run;
    snprintf( t.name, sizeof(t.name), "%s", name );
    snprintf( t.wmesg, sizeof(t.wmesg), "%s", wmesg );
    return t;
}

static int longest_line( void )
{
    int most = 0, n = 0;
    const char *p;
    for (p = text; *p; p++) if (*p == '\n') n = 0; else if (++n > most) most = n;
    return most;
}

/* the sampler's own handler and timer, on this machine: a busy loop's samples are in the loop, a system call's in the kernel */
__attribute__((noinline)) static void spin( double ms )
{
    const uint64_t end = now_us() + (uint64_t)(ms * 1000);
    while (now_us() < end) { volatile unsigned long i; for (i = 0; i < 100000; i++) ; }
}

extern long raw_getppid( void );
__asm__( ".text\n.globl raw_getppid\nraw_getppid:\n\tmovl $110,%eax\n\tsyscall\n\tret\n" );

static void test_sampler( void )
{
    static struct ps4_code_sample s[4096];
    static const unsigned char code[64] = { [8] = 0xb8, 0xc6, 0x01, 0, 0, 0x49, 0x89, 0xca, 0x0f, 0x05, 0x72,
                                            [32] = 0x48, 0xc7, 0xc0, 0x04, 0, 0, 0, 0x0f, 0x05, 0xc3, [60] = 0x0f, 0x05 };
    static unsigned char pages[2][4096] __attribute__((aligned(4096)));
    uint64_t cursor = 0, end;
    unsigned int n, i, in = 0, kernel = 0, called = 0;

    CHECK( ps4_code_in_kernel( code + 18 ) == 454 );  /* behind the instruction */
    CHECK( ps4_code_in_kernel( code + 16 ) == 454 );  /* at it: the call starts again */
    CHECK( ps4_code_in_kernel( code + 17 ) == 0 );
    CHECK( ps4_code_in_kernel( code + 41 ) == 4 );
    CHECK( ps4_code_in_kernel( code + 20 ) == 0 );
    pages[1][0] = 0x0f, pages[1][1] = 0x05;            /* the number is on the page before: not read */
    CHECK( ps4_code_in_kernel( pages[1] ) == 0xffff );
    CHECK( ps4_code_in_kernel( pages[1] + 2 ) == 0xffff );
    CHECK( ps4_code_in_kernel( pages[1] + 1 ) == 0 );
    pages[0][4095] = 0x0f;
    CHECK( ps4_code_in_kernel( pages[0] + 4095 ) == 0 );

    CHECK( !ps4_code_samples_start( 4000 ) );
    spin( 600 );
    n = ps4_code_samples_next( &cursor, s, 4096 );
    for (i = 0; i < n; i++)
        in += s[i].rip >= (uintptr_t)spin - 4096 && s[i].rip < (uintptr_t)spin + 4096 && !s[i].call && s[i].tid == (uint32_t)getpid();
    CHECK( n >= 20 && in * 10 >= n * 7 );
    for (end = now_us() + 600000; now_us() < end; ) for (i = 0; i < 2000; i++) raw_getppid();
    n = ps4_code_samples_next( &cursor, s, 4096 );
    for (i = 0; i < n; i++) kernel += s[i].call != 0, called += s[i].call == 110;
    CHECK( n >= 20 && called * 10 >= n * 5 && called == kernel );
    CHECK( !ps4_code_samples_next( &cursor, s, 4096 ) || cursor );
    { struct itimerval off = { { 0, 0 }, { 0, 0 } }; setitimer( ITIMER_PROF, &off, NULL ); }
    while (ps4_code_samples_next( &cursor, s, 4096 )) ;
}

/* a table of two functions with a gap behind each: 0x100 to 0x180 and 0x200 to 0x210 behind its head */
static void test_unwind( void )
{
    static union { unsigned char b[512]; int32_t w[128]; } t;
    const unsigned long long top = (unsigned long long)&t;
    unsigned long long r[2];

    t.b[0] = 1, t.b[1] = 0x1b, t.b[2] = 0x03, t.b[3] = 0x3b;
    t.w[2] = 2;
    t.w[3] = 0x100, t.w[4] = 64, t.w[5] = 0x200, t.w[6] = 128;
    t.w[64 / 4 + 3] = 0x80, t.w[128 / 4 + 3] = 0x10;
    CHECK( unwind_function( t.b, 28, top + 0x17f, r ) == 1 && r[0] == top + 0x100 && r[1] == top + 0x180 );
    CHECK( unwind_function( t.b, 28, top + 0x187, r ) == 0 && r[0] == top + 0x180 && r[1] == top + 0x190 );
    CHECK( unwind_function( t.b, 28, top + 0x20f, r ) == 1 && r[0] == top + 0x200 );
    CHECK( unwind_function( t.b, 28, top + 0x210, r ) == 0 && unwind_function( t.b, 28, top + 0xff, r ) == 0 );
    CHECK( unwind_function( t.b, 20, top + 0x100, r ) == 0 );  /* (a table cut short) */
}

int main( int argc, char **argv )
{
    const int print = argc > 1 && !strcmp( argv[1], "print" );
    static struct ps4_code_sample samples[SAMPLES];
    struct figures a = { 0 }, b = { 0 };
    uint64_t cursor = 0;
    unsigned int i, k, block;
    uint64_t run[4] = { 5000000, 90000000, 0, 0 };

    if (!print) test_sampler(), test_unwind();
    strcpy( program, "some-game shipping.EXE" );
    main_tid = 101;
    sample_us = 11000;
    modules = calloc( MODULES, sizeof(*modules) );
    minute.places = calloc( MINUTE_PLACES, sizeof(*minute.places) );

    read_modules();
    CHECK( module_count == 5 );
    CHECK( find_module( 0x140000000ull ) && !strcmp( find_module( 0x140000000ull )->name, "exe" ) );
    CHECK( !find_module( 0x149000000ull ) && !find_module( 0x13fffffffull ) );
    CHECK( find_module( 0x180001234ull )->class == IN_DXVK && find_module( 0x170000010ull )->class == IN_WINE );
    CHECK( find_module( 0x1a0000000ull )->class == IN_WINE );  /* (Wine's own Direct3D 9) */
    CHECK( !strcmp( find_module( 0x190000000ull )->name, "PhysX_3_x" ) && find_module( 0x190000000ull )->class == IN_GAME );

    /* 10 s of 40 looks: the main thread runs 70%, stands ready 5%, sleeps in uwait; worker sleeps; one that starts in it */
    for (block = 1; block <= (print ? 7 : 1); block++)
    {
        const uint64_t t0 = 1000000ull + (block - 1) * 10000000ull;

        for (k = block > 1; k <= 40; k++)
        {
            ps4_kstate_thread_t seen[4];
            const int n = k > 20 || block > 1 ? 4 : 3;

            if (k) run[0] += 175000, run[1] += 25000, run[2] += 1000;
            if (k > 20) run[3] += 50000;
            seen[0] = T( 101, "wineps4.bin", k % 20 == 0 ? 2 : k % 4 ? 2 : 3, k % 20 == 0 ? 0xff : k % 4 ? 3 : 0xff, "uwait", run[0] );
            seen[1] = T( 102, "Foreground, Work", 3, 0xff, k & 1 ? "uwait" : "select", run[1] );
            seen[2] = T( 103, OWN_NAME, 3, 0xff, "nanslp", run[2] );
            seen[3] = T( 104, "", 2, 2, "", run[3] );
            frames_presented = (block - 1) * 400 + k * 10;
            look( seen, n, t0 + k * 250000 );
        }
        for (i = 0; i < THREADS; i++) if (threads[i].tid == 101) break;
        CHECK( threads[i].run - threads[i].run_start == 7000000 );

        /* its samples: 1000, of them 300 in one function of the game over 3 addresses, 100 in a small one without an
         * entry, 200 in DXVK, 100 in ntdll, 150 in the Unix side, 100 in the kernel (60 of _umtx_op), 50 nowhere */
        for (i = 0; i < 1000; i++)
        {
            struct ps4_code_sample s = { 0, 101, 0, 0 };
            if (i < 300) s.rip = 0x140001a00ull + i % 3 * 0x20;
            else if (i < 400) s.rip = 0x140002010ull;
            else if (i < 600) s.rip = 0x180000900ull + (i & 1) * 0x100;
            else if (i < 700) s.rip = 0x170000300ull;
            else if (i < 850) s.rip = 0x812340ull + (i & 7);
            else if (i < 910) s.rip = 0x812390ull, s.call = 454;
            else if (i < 950) s.rip = 0x813390ull, s.call = 0xffff;
            else s.rip = 0x7f0000001000ull;
            samples[(i * 619) % 1000] = s;
        }
        for (; i < 1100; i++) samples[i] = (struct ps4_code_sample){ 0x140005100ull + (i - 1000) * 0x100, 102, 0, 0 };
        ring_of = samples, ring_left = 1100;
        ncrossed = 0;
        crossed[ncrossed].tid = 101, crossed[ncrossed].key = 0x4, crossed[ncrossed].name = "NtWaitForAlertByThreadId", crossed[ncrossed].count = 4000, crossed[ncrossed++].ticks = 3000000000ull;
        crossed[ncrossed].tid = 101, crossed[ncrossed].key = 0x812345, crossed[ncrossed].name = NULL, crossed[ncrossed].count = 40000, crossed[ncrossed++].ticks = 200000000ull;
        crossed[ncrossed].tid = 101, crossed[ncrossed].key = 0x1123, crossed[ncrossed].name = NULL, crossed[ncrossed].count = 400, crossed[ncrossed++].ticks = 2000000ull;
        for (i = 0; i < 20; i++) crossed[ncrossed].tid = 102, crossed[ncrossed].key = 0x20 + i, crossed[ncrossed].name = "NtSomeVeryLongNameOfASystemCallThatIsLongerThanAny", crossed[ncrossed].count = 400, crossed[ncrossed++].ticks = 2000000ull;
        a.us = t0, a.ticks = t0 * 2000, a.frames = (block - 1) * 400, a.gpu = (block - 1) * 400000000ull;
        b.us = t0 + 10000000, b.ticks = b.us * 2000, b.frames = block * 400, b.gpu = block * 400000000ull;
        b.usage.ru_minflt = a.usage.ru_minflt + 4000, b.usage.ru_nvcsw = a.usage.ru_nvcsw + 80000, b.usage.ru_nivcsw = a.usage.ru_nivcsw + 4000;
        frame_longest_us = 64000;
        run_report( block, &a, &b, &cursor, samples );
        a.usage = b.usage;
        if (print) printf( "[ %6.2f] %s", b.us / 1e6, "" );
        if (print) { char *p, *q; for (p = text; *p; p = q + 1) { if (!(q = strchr( p, '\n' ))) break; printf( "%s%.*s\n", p == text ? "" : "[  99.99] ", (int)(q - p), p ); } }
    }
    if (print) return 0;

    CHECK( strstr( text, "wineps4: frame report 1 of some-game shipping.EXE (pid " ) == text );
    CHECK( strstr( text, "): 10.0 s, 400 frames, 40.0 a second, 25.00 ms a frame, the longest 64 ms; GPU 10.00 ms a frame; "
                         "10.0 page faults a frame, 0.0 from the disk; 210.0 switches, 10.0 forced; every thread: 22.48 ms of CPU, " ) );
    CHECK( strstr( text, "131.0 crossings; the report: 0.40% of a core, 110 samples a second, 41 looks\n" ) );
    /* 7000 ms of 400 frames; 2 of 40 looks ready; the rest the wait's */
    CHECK( strstr( text, " t 101 wineps4.bin, main: cpu 17.50 ready 1.25 wait 6.25 (uwait 6.25)\n" ) );
    CHECK( strstr( text, " t 102 Foreground__Work: cpu 2.50 ready 0.00 wait 22.50 (uwait 11.25, select 11.25)\n" ) );
    CHECK( strstr( text, " t 104 -: cpu 2.38 ready 0.00 wait 22.62\n" ) );  /* (first seen in the first window: from then on) */
    CHECK( strstr( text, " x 101: 111.0 crossings 4.00 ms: NtWaitForAlertByThreadId 10.0 3.75, unix+12000 100.0 0.25, call1123 1.0 0.00\n" ) );
    CHECK( strstr( text, " s 101: 1000 samples: game 40.0 dxvk 20.0 wine 10.0 unix 15.0 kernel 10.0 other 5.0\n" ) );
    CHECK( strstr( text, " c 101: exe+1a00 30.0, unix+12000 15.0, " ) );
    CHECK( strstr( text, "exe~2000 10.0" ) && strstr( text, "d3d11+900 10.0" ) && strstr( text, "d3d11+a00 10.0" ) );
    CHECK( strstr( text, "ntdll+300 10.0" ) && strstr( text, "sys454 6.0" ) && strstr( text, "sys:unix+13000 4.0" ) );
    CHECK( strstr( text, "at~7f0000000000 5.0" ) );
    CHECK( strstr( text, " s 102: 100 samples: game 100.0 " ) );
    CHECK( live_told == 4 && functions_asked < 200 );
    CHECK( !strstr( text, " m 101: " ) && !strstr( text, " r 101: " ) && minute.samples == 1000 );

    /* the minute (the sixth block's): those samples and 1000 more, half of them in another megabyte of the program */
    {
        ps4_kstate_thread_t again = T( 101, "wineps4.bin", 2, 1, "", run[0] );
        look( &again, 1, 11250000 );
    }
    for (i = 0; i < 1000; i++) samples[i] = (struct ps4_code_sample){ i & 1 ? 0x144500a10ull : 0x140001a00ull, 101, 0, 0 };
    ring_of = samples, ring_left = 1000;
    run_report( 6, &a, &b, &cursor, samples );
    CHECK( strstr( text, " r 101: 0 45.0, 45 25.0\n" ) );
    CHECK( strstr( text, " m 101: exe+1a00 40.00, exe+4500a00 25.00, unix+12000 7.50, " ) );
    CHECK( strstr( text, ", sys:unix+13000 2.00\n" ) && minute.samples == 0 && minute.count == 0 );
    CHECK( strlen( text ) < 6144 && longest_line() < LINE_MAX_BYTES );
    CHECK( looks_start.at == looks_end.at && looks_in_window == 0 && threads[0].looks == 0 );

    /* the worst block: every line full */
    for (i = 0; i < THREADS; i++) crossed[i % 64].tid = 0;
    ncrossed = 0;
    {
        ps4_kstate_thread_t seen[THREADS];
        for (k = 0; k < 40; k++)
        {
            for (i = 0; i < 250; i++)
            {
                char w[9];
                snprintf( w, sizeof(w), "wait%04u", k % 7 );
                seen[i] = T( 1000 + i, "A long name here", 3, 0xff, w, 100000000ull + k * 200000ull * (i + 1) / 250 );
            }
            look( seen, 250, 12000000ull + k * 250000 );
        }
        for (i = 0; i < 20000; i++)
            samples[i] = (struct ps4_code_sample){ 0x148000100ull + (i % 1900) * 0x100, 1248 + (i & 1), 0, 0 };
        ring_of = samples, ring_left = 20000;
        for (i = 0; i < 40; i++) crossed[ncrossed].tid = 1248 + (i & 1), crossed[ncrossed].key = 0x812345 + i * 0x1000, crossed[ncrossed].name = "NtSomeVeryLongNameOfASystemCallThatIsLongerThanAny", crossed[ncrossed].count = 4000000, crossed[ncrossed++].ticks = 20000000000ull;
        main_tid = 1249;  /* (its minute too) */
        a = b, b.us += 10000000, b.ticks += 20000000000ull, b.frames = a.frames;  /* and not one frame in it */
        run_report( 100002, &a, &b, &cursor, samples );
        CHECK( strstr( text, " 0 frames, 0.0 a second, 10000.00 ms a frame" ) );
        CHECK( strlen( text ) < 6144 && longest_line() < LINE_MAX_BYTES );
        CHECK( strstr( text, "others" ) != NULL && strstr( text, "100002 m 1249: " ) );
        printf( "the fullest block: %u bytes, its longest line %d\n", (unsigned int)strlen( text ), longest_line() );
    }

    /* no frame yet: what was gathered isn't the first report's */
    {
        ps4_kstate_thread_t t = T( 1249, "wineps4.bin", 2, 1, "", 900000000ull );
        look( &t, 1, 23000000 );
        ring_of = samples, ring_left = SAMPLES + 100;
        skip_window( &cursor, samples );
        CHECK( !ring_left && live_told >= 1 && !looks_in_window );
        CHECK( find_thread( 1249 )->run_start == 900000000ull && looks_start.at == 23000000 );
        /* a window without one look: the next report has its time too, not the thread's whole life as one window's */
        pthread_mutex_lock( &looks_lock );
        looks_turn();
        pthread_mutex_unlock( &looks_lock );
        frames_presented += 100;
        t.runtime_us += 1000000;
        look( &t, 1, 25000000 );
        ring_left = 0, ncrossed = 0;
        a = b, b.us += 2000000, b.ticks += 4000000000ull, b.frames += 100;
        run_report( 100003, &a, &b, &cursor, samples );
        CHECK( strstr( text, " t 1249 wineps4.bin, main: cpu 10.00 ready 0.00 wait 10.00\n" ) );
    }
    CHECK( !ps4_frame_report_on() );
    setenv( "WINEPS4_FRAME_REPORT", "1", 1 );
    CHECK( ps4_frame_report_on() );
    printf( "frame report: %d checks, %d failed\n", checks, failed );
    return failed != 0;
}
