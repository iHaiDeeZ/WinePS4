/* Host test of buffers made of several runs of direct memory (v01.58), on a simulated pool: Mesa's ac_ps4_pieces.h and
 * ps4_map_memory, and WinePS4's memory layer beside them, as a game's process has both. First the pieces by themselves,
 * then a game's run with DXVK's allocator as its source has it (chunks of up to 256 MiB, half when refused, twice each),
 * once as up to v01.57 (WINEPS4_VM_PIECES=0 and one run a buffer) and once as now. From the repository root in WSL:
 * M=$HOME/wineps4-build/src/mesa-gl/src/amd/common; sed -n '/^ps4_map_memory(/,/^}/p' $M/ac_ps4_drm.c > /tmp/map_memory.inc
 * clang -O1 -g -I$M -I/tmp -ffunction-sections -fdata-sections -Wl,--gc-sections -fsanitize=address,undefined \
 *     tests/gpu-pieces.c -o /tmp/wineps4-gpu-pieces && /tmp/wineps4-gpu-pieces */
#include <stddef.h>
static void *test_memset( void *p, int c, size_t len );
#include <string.h>
#define memset( p, c, len ) ((uintptr_t)(p) >= 0x2000000000 && (uintptr_t)(p) < 0x5000000000 ? test_memset( p, c, len ) : (memset)( p, c, len ))
#include "../port/ps4_wine_vm.c"
#undef NDEBUG
#include <assert.h>
#include "ac_ps4_pieces.h"

#define MIB(n) ((uint64_t)(n) << 20)
#define PHYS_PAGES (4608u << (20 - PAGE_SHIFT))
#define VA_BASE    ((uintptr_t)0x2000000000)   /* the program's */
#define GPU_BASE   ((uintptr_t)0x4000000000)   /* the GPU's window */
#define VA_PAGES   (32u << (30 - PAGE_SHIFT))

int ps4_outside_process;
static uint32_t owner[PHYS_PAGES], mapped_at[PHYS_PAGES], serial;  /* (0: free) */
static uint32_t va_phys[2][VA_PAGES];
static unsigned long asks, maps, allocs;
static off_t race_at = -1;  /* another process takes this page before the next allocation */

size_t sceKernelGetDirectMemorySize( void ) { return (size_t)PHYS_PAGES * HOST_PAGE; }

int32_t sceKernelAvailableDirectMemorySize( off_t start, off_t end, size_t align, off_t *start_out, size_t *size_out )
{
    unsigned int i, run = 0, best = 0, at = 0;
    asks++;
    for (i = start >> PAGE_SHIFT; i < (unsigned int)(end >> PAGE_SHIFT); i++)
    {
        run = owner[i] ? 0 : run + 1;
        if (run > best) best = run, at = i + 1 - run;
    }
    if (!best) return 0x80020023;
    *start_out = (off_t)at << PAGE_SHIFT;
    *size_out = (size_t)best << PAGE_SHIFT;
    return 0;
}

int32_t sceKernelAllocateDirectMemory( off_t start, off_t end, size_t len, size_t align, int32_t type, off_t *phys )
{
    const unsigned int n = len >> PAGE_SHIFT, step = align >> PAGE_SHIFT ? align >> PAGE_SHIFT : 1;
    unsigned int i, k;

    assert( n && !(len & (HOST_PAGE - 1)) && !(start & (HOST_PAGE - 1)) );
    if (race_at >= 0) owner[race_at >> PAGE_SHIFT] = ++serial, race_at = -1;
    for (i = (start >> PAGE_SHIFT) + step - 1; i -= i % step, i + n <= (unsigned int)(end >> PAGE_SHIFT); i += k + step)
    {
        for (k = 0; k < n && !owner[i + k]; k++) ;
        if (k < n) continue;
        serial++;
        allocs++;
        for (k = 0; k < n; k++) owner[i + k] = serial;
        *phys = (off_t)i << PAGE_SHIFT;
        return 0;
    }
    return 0x80020023;
}

int32_t sceKernelReleaseDirectMemory( off_t start, size_t len )
{
    const uint32_t id = owner[start >> PAGE_SHIFT];
    for (unsigned int i = start >> PAGE_SHIFT; i < (start + len) >> PAGE_SHIFT; i++)
    {
        assert( owner[i] && !mapped_at[i] && owner[i] == id );  /* (a part of one allocation) */
        owner[i] = 0;
    }
    return 0;
}

static uint32_t *va_slot( uintptr_t at )
{
    const int gpu = at >= GPU_BASE;
    const uintptr_t page = (at - (gpu ? GPU_BASE : VA_BASE)) >> PAGE_SHIFT;
    assert( page < VA_PAGES );
    return &va_phys[gpu][page];
}

static uintptr_t next_va = VA_BASE;
static int refuse = 1;
int32_t sceKernelReserveVirtualRange( void **addr, size_t len, int32_t flags, size_t alignment )
{
    if (refuse) return -1;
    if (flags & SCE_FIXED) return 0;
    *addr = (void *)next_va;
    next_va += len;
    return 0;
}

int32_t sceKernelMunmap( void *addr, size_t len )
{
    for (uintptr_t at = (uintptr_t)addr; at < (uintptr_t)addr + len; at += HOST_PAGE)
    {
        uint32_t *slot = va_slot( at );
        if (*slot) mapped_at[*slot - 1] = 0, *slot = 0;
    }
    return 0;
}

static int maps_until_failure = -1;
int32_t sceKernelMapDirectMemory( void **addr, size_t len, int32_t prot, int32_t flags, off_t phys, size_t align )
{
    maps++;
    if (!maps_until_failure) return 0x80020001;
    if (maps_until_failure > 0) maps_until_failure--;
    if (!*addr) *addr = (void *)next_va, next_va += len;
    for (size_t i = 0; i < len >> PAGE_SHIFT; i++)
    {
        const uint32_t p = (phys >> PAGE_SHIFT) + i;
        uint32_t *slot = va_slot( (uintptr_t)*addr + (i << PAGE_SHIFT) );
        assert( owner[p] && !mapped_at[p] && !*slot && owner[p] == owner[phys >> PAGE_SHIFT] );  /* (one allocation a call) */
        mapped_at[p] = 1;
        *slot = p + 1;
    }
    return 0;
}

int32_t sceKernelMprotect( const void *addr, size_t len, int32_t prot ) { return 0; }
int32_t sceKernelMapNamedSystemFlexibleMemory( void **a, size_t l, int32_t p, int32_t f, const char *n ) { abort(); }
int32_t sceKernelMapNamedFlexibleMemory( void **a, size_t l, int32_t p, int32_t f, const char *n ) { abort(); }
int32_t sceKernelAvailableFlexibleMemorySize( size_t *size ) { *size = 0; return 0; }
static void *test_memset( void *p, int c, size_t len ) { return p; }

/* Mesa's ps4_map_memory, as it stands in ac_ps4_drm.c */
#define PS4_PAGE HOST_PAGE
#define PS4_MAP_FIXED SCE_FIXED
#define MIN2( a, b ) ((a) < (b) ? (a) : (b))
struct amdgpu_bo { off_t phys; struct ps4_piece *pieces; unsigned num_pieces; };
static bool ps4_reserve( uint64_t at, uint64_t size ) { return true; }
static int
#include "map_memory.inc"

static uint64_t total_free( uint64_t *largest )
{
    uint64_t total = 0, run = 0;
    *largest = 0;
    for (unsigned int i = 0; i < PHYS_PAGES; i++)
    {
        run = owner[i] ? 0 : run + HOST_PAGE;
        if (!owner[i]) total += HOST_PAGE;
        if (run > *largest) *largest = run;
    }
    return total;
}

static unsigned int seed = 7;
static unsigned int rnd( unsigned int n ) { seed = seed * 1103515245u + 12345u; return (seed >> 8) % n; }

static void test_pieces( void )
{
    struct ps4_piece *pieces;
    struct amdgpu_bo bo = {0};
    uint64_t free_bytes, largest, sum, before;
    unsigned int i, k, n, rounds = 0, made = 0;
    void *at;

    for (rounds = 0; rounds < 300; rounds++)
    {
        const uint64_t need = (uint64_t)(1 + rnd( rounds % 3 ? 6000 : 20000 )) * HOST_PAGE, leave = MIB( rnd( 64 ) );

        /* a pool cut in pieces: runs of 16 KiB to 8 MiB, others' memory between them */
        for (i = 0; i < PHYS_PAGES; )
        {
            const int is_free = i >= PHYS_PAGES / 8 ? 0 : rnd( 2 );
            for (n = 1 + rnd( rnd( 3 ) ? 40 : 512 ); n && i < PHYS_PAGES; n--, i++) owner[i] = is_free ? 0 : 1, mapped_at[i] = 0;
            if (i < PHYS_PAGES) owner[i++] = 1;
        }
        serial = 1;
        before = total_free( &largest );
        if (rnd( 4 ) == 0)  /* (and one page of the longest run goes as we look) */
        {
            size_t size;
            sceKernelAvailableDirectMemorySize( 0, sceKernelGetDirectMemorySize(), HOST_PAGE, &race_at, &size );
        }
        n = ps4_alloc_pieces( need, 3, leave, &pieces, &free_bytes );
        race_at = -1;
        if (!n)
        {
            assert( !pieces );
            assert( total_free( &largest ) + HOST_PAGE >= before );  /* nothing kept */
            continue;
        }
        made++;
        for (sum = 0, i = 0; i < n; i++)
        {
            assert( pieces[i].size && !(pieces[i].size % HOST_PAGE) && !(pieces[i].phys % PS4_PIECE_ALIGN) );
            if (i + 1 < n) assert( !(pieces[i].size % PS4_PIECE_ALIGN) );  /* (what follows stays aligned) */
            sum += pieces[i].size;
        }
        assert( sum == need && total_free( &largest ) >= leave );
        /* mapped whole, in part, and with a map refused half way */
        bo.pieces = pieces, bo.num_pieces = n, bo.phys = pieces[0].phys;
        at = (void *)GPU_BASE;
        assert( !ps4_map_memory( &bo, &at, 0, need, 0x33, PS4_MAP_FIXED ) && at == (void *)GPU_BASE );
        for (k = 0, i = 0; i < n; i++)
            for (uint64_t o = 0; o < pieces[i].size; o += HOST_PAGE, k++)
                assert( va_phys[1][k] == (pieces[i].phys + (off_t)o) / HOST_PAGE + 1 );
        assert( k == need / HOST_PAGE && !va_phys[1][k] );
        sceKernelMunmap( at, need );
        if (need > 3 * HOST_PAGE)
        {
            const uint64_t off = (1 + rnd( need / HOST_PAGE - 2 )) * (uint64_t)HOST_PAGE, len = need - off;
            assert( !ps4_map_memory( &bo, &at, off, len, 0x33, PS4_MAP_FIXED ) );
            for (k = 0; k < len / HOST_PAGE; k++) assert( va_phys[1][k] );
            assert( !va_phys[1][k] );
            sceKernelMunmap( at, len );
        }
        maps_until_failure = n / 2;
        assert( ps4_map_memory( &bo, &at, 0, need, 0x33, PS4_MAP_FIXED ) );
        maps_until_failure = -1;
        for (k = 0; k < need / HOST_PAGE; k++) assert( !va_phys[1][k] );
        ps4_release_pieces( pieces, n );
        free( pieces );
    }
    printf( "pieces: %u rounds, %u buffers made of pieces\n", rounds, made );
    assert( made > 100 && made < rounds );
    memset( owner, 0, sizeof(owner) );
    memset( mapped_at, 0, sizeof(mapped_at) );
}

/* --- a game's run ------------------------------------------------------------------------------ */

static int pieces_now;
static struct chunk { struct ps4_piece *pieces; unsigned int count; off_t phys; uint64_t size, used; } chunks[512];
static unsigned int num_chunks, refused, too_little, from_system;
static int system_memory;  /* (the driver refuses a chunk on purpose only of the GPU's own memory) */
static uint64_t gpu_bytes, next_chunk = MIB( 4 ), cleaned_longest;

static int gpu_memory( struct chunk *c, uint64_t size )  /* ac_drm_bo_alloc, without the waits */
{
    const int is_chunk = !system_memory && pieces_now && ps4_is_chunk( size );
    const uint64_t leave = pieces_now ? PS4_PIECES_LEAVE : 0;
    uint64_t free_bytes;
    int tries;

    memset( c, 0, sizeof(*c) );
    for (tries = is_chunk && ps4_chunk_too_big( size ) ? 2 : 0; tries < 2; tries++)
    {
        c->size = size;
        if (!sceKernelAllocateDirectMemory( 0, sceKernelGetDirectMemorySize(), size + 65536, 131072, 3, &c->phys )) return 1;
        if (leave && (c->count = ps4_alloc_pieces( size + 65536, 3, leave, &c->pieces, &free_bytes ))) return 1;
        if (!tries && !ac_ps4_reclaim_memory( size )) break;
    }
    if (pieces_now && !is_chunk && (c->count = ps4_alloc_pieces( size + 65536, 3, PS4_PIECES_LEAVE_LAST, &c->pieces, &free_bytes ))) return 1;
    c->size = 0;
    refused++;
    return 0;
}

static void gpu_resource( uint64_t size )  /* DXVK's allocateMemory */
{
    unsigned int i;
    uint64_t want;

    for (i = 0; i < num_chunks; i++)
        if (chunks[i].size - chunks[i].used >= size) { chunks[i].used += size; return; }
    assert( num_chunks < 512 );
    if (size * 4 > MIB( 256 )) want = size;
    else for (want = next_chunk; want < size * 4; want *= 2) ;
    while (want >= size && want >= MIB( 4 ))
    {
        if (gpu_memory( &chunks[num_chunks], want ) || gpu_memory( &chunks[num_chunks], want ))
        {
            chunks[num_chunks++].used = size;
            gpu_bytes += want;
            if (want > cleaned_longest) cleaned_longest = want;
            if (next_chunk < MIB( 256 ) && next_chunk <= gpu_bytes / 2) next_chunk *= 2;
            return;
        }
        want /= 2;
    }
    /* then DXVK asks for the same of system memory */
    system_memory = 1;
    for (want = size > MIB( 64 ) ? size : MIB( 64 ); pieces_now && want >= size && want >= MIB( 4 ); want /= 2)
        if (gpu_memory( &chunks[num_chunks], want ))
        {
            chunks[num_chunks++].used = size;
            gpu_bytes += want;
            from_system++;
            system_memory = 0;
            return;
        }
    system_memory = 0;
    too_little++;
}

static struct block { uintptr_t at; size_t size; } blocks[6000];
static unsigned int program_refused;

static void program_get( struct block *b, size_t size )
{
    b->at = next_va, b->size = size;
    next_va += size;
    assert( next_va < VA_BASE + ((uintptr_t)VA_PAGES << PAGE_SHIFT) );
    assert( reserve_pages( b->at, b->at + size ) );
    if (!back_range( b->at, b->at + size, PROT_READ | PROT_WRITE ))
    {
        release_range( b->at, b->at + size );
        b->size = 0;
        program_refused++;
    }
}

static void program_drop( struct block *b )
{
    if (b->size) assert( !release_range( b->at, b->at + b->size ) );
    b->size = 0;
}

/* now: 0 as v01.57 was, 1 the GPU's and the program's memory both in pieces, 2 as it ships since v01.60: the GPU's in
 * pieces, the program's only when there is nothing else (v01.65; not at all before, and no test had this pair: the
 * program was refused 150 to 340 requests in a run) */
static void test_game( int now, unsigned int first_seed )
{
    struct chunk extra;
    uint64_t largest, all;
    off_t desktop[24];
    unsigned int i, step, first_refused = 0;

    pieces_now = now != 0;
    pieces_on = now == 1;
    pieces_last = now != 0;
    direct_last = now == 2 ? 128u << 20 : direct_reserve;
    num_chunks = from_system = refused = too_little = program_refused = 0;
    gpu_bytes = cleaned_longest = 0;
    next_chunk = MIB( 4 );
    next_va = VA_BASE;
    seed = first_seed;
    asks = maps = allocs = 0;
    /* the desktop, the services and what the pool lost to them: 1.7 GiB, as run5's log has it at the game's start */
    for (i = 0; i < 24; i++) assert( !sceKernelAllocateDirectMemory( 0, sceKernelGetDirectMemorySize(), MIB( 71 ), HOST_PAGE, 0, &desktop[i] ) );
    for (i = 0; i < 24; i += 6) sceKernelReleaseDirectMemory( desktop[i], MIB( 71 ) );

    /* the menu: programs' memory and the GPU's by turns; then two level loads, each with a peak that goes back */
    for (step = 0; step < 12000; step++)
    {
        const int loading = (step > 3000 && step < 6000) || (step > 8000 && step < 11000);
        struct block *b = &blocks[rnd( loading ? 6000 : 2500 )];

        if (b->size) program_drop( b );
        else program_get( b, (size_t)(1 + rnd( rnd( 12 ) ? 18 : 240 )) * HOST_PAGE );
        if (loading && b->size == 0) program_get( b, (size_t)(1 + rnd( 100 )) * HOST_PAGE );
        if (step == 6000 || step == 11000) for (i = 2500; i < 6000; i++) if (rnd( 4 )) program_drop( &blocks[i] );
        if (step % (loading ? 7 : 30) == 0) gpu_resource( (uint64_t)(1 + rnd( rnd( 9 ) ? 90 : 700 )) * HOST_PAGE );
        if (refused && !first_refused)
        {
            all = total_free( &largest );
            first_refused = step;
            printf( "  first refusal at step %u: %llu MiB free, the largest run %llu\n", step, (unsigned long long)all >> 20,
                    (unsigned long long)largest >> 20 );
        }
    }
    all = total_free( &largest );
    printf( "  %s: %u of the GPU's requests refused, %u with nothing smaller either, %u of the program's; the GPU has %llu MiB, "
            "the program %llu; %llu MiB free, the largest run %llu; the longest chunk to clean %llu MiB; %lu allocations, %lu asks, "
            "%lu maps\n",
            now == 2 ? "as it ships" : now ? "all in pieces" : "v01.57", refused, too_little, program_refused, (unsigned long long)gpu_bytes >> 20, backed_direct >> 6,
            (unsigned long long)all >> 20, (unsigned long long)largest >> 20, (unsigned long long)cleaned_longest >> 20, allocs, asks, maps );
    /* a render target of 31 MiB now: as large as they come, and no chunk DXVK could halve */
    i = gpu_memory( &extra, MIB( 31 ) );
    printf( "  a buffer of 31 MiB then: %s\n", i ? "made" : "refused" );
    if (now == 2) assert( !too_little && !program_refused );
    else if (now) assert( i && !too_little && !program_refused );
    else assert( !i && too_little && program_refused );  /* (what this is about) */
    if (i) { if (extra.count) ps4_release_pieces( extra.pieces, extra.count ); else sceKernelReleaseDirectMemory( extra.phys, MIB( 31 ) + 65536 ); free( extra.pieces ); }

    /* all of it back: nothing lost */
    for (i = 0; i < num_chunks; i++)
    {
        if (chunks[i].count) ps4_release_pieces( chunks[i].pieces, chunks[i].count );
        else sceKernelReleaseDirectMemory( chunks[i].phys, chunks[i].size + 65536 );
        free( chunks[i].pieces );
    }
    for (i = 0; i < 6000; i++) program_drop( &blocks[i] );
    ps4_vm_give_back( &i );
    assert( !i && !backed_direct );
    for (i = 0; i < 24; i++) if (i % 6) sceKernelReleaseDirectMemory( desktop[i], MIB( 71 ) );
    assert( total_free( &largest ) == (uint64_t)PHYS_PAGES * HOST_PAGE );
    trim_at = trim_pages;
    given_back = 0;
}

int main( void )
{
    pthread_once( &vm_once, vm_init );
    refuse = 0;
    setvbuf( stdout, NULL, _IONBF, 0 );
    test_pieces();
    test_game( 0, 11 );
    test_game( 1, 11 );
    for (unsigned int i = 11; i < 19; i++) test_game( 2, i );
    puts( "buffers from pieces: ok" );
    return 0;
}
