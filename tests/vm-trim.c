/* Host test of WinePS4's memory layer giving freed direct memory back (v01.53), on a simulated kernel: 512 MiB of
 * direct memory by the page, who has it allocated and where it is mapped, with a stamp on each page's contents.
 * Checked at each step: no page is mapped twice or while the app doesn't have it, none is released while it is
 * mapped, a page is zero when a program gets it, and nothing is lost at the end. From the repository root in WSL:
 * clang -O1 -g -ffunction-sections -fdata-sections -Wl,--gc-sections -fsanitize=address,undefined tests/vm-trim.c \
 *     -o /tmp/wineps4-vm-trim && /tmp/wineps4-vm-trim */
#include <stddef.h>
static void *test_memset( void *p, int c, size_t len );
#include <string.h>
#define memset( p, c, len ) ((uintptr_t)(p) >= 0x2000000000 && (uintptr_t)(p) < 0x3000000000 ? test_memset( p, c, len ) : (memset)( p, c, len ))
#include "../port/ps4_wine_vm.c"
#undef NDEBUG
#include <assert.h>

int ps4_outside_process;
#define PHYS_PAGES (512u << 20 >> PAGE_SHIFT)
#define VA_BASE    ((uintptr_t)0x2000000000)
#define VA_PAGES   (4 * PHYS_PAGES)
static unsigned char allocated[PHYS_PAGES], zero[PHYS_PAGES];
static uint32_t mapped_at[PHYS_PAGES];  /* the page of the address space + 1 */
static uint32_t va_phys[VA_PAGES];      /* the physical page + 1 */
static unsigned long releases, allocations, released_pages;
static unsigned int free_phys = PHYS_PAGES;
static unsigned int owner[PHYS_PAGES];  /* which allocation a page is of: one call must stay in one (v00.46) */

size_t sceKernelGetDirectMemorySize( void ) { return (size_t)PHYS_PAGES * HOST_PAGE; }

int32_t sceKernelAvailableDirectMemorySize( off_t start, off_t end, size_t align, off_t *start_out, size_t *size_out )
{
    unsigned int i, run = 0, best = 0, at = 0;
    for (i = start >> PAGE_SHIFT; i < (unsigned int)(end >> PAGE_SHIFT); i++)
    {
        run = allocated[i] ? 0 : run + 1;
        if (run > best) best = run, at = i + 1 - run;
    }
    *start_out = (off_t)at << PAGE_SHIFT;
    *size_out = (size_t)best << PAGE_SHIFT;
    return 0;
}

int32_t sceKernelAllocateDirectMemory( off_t start, off_t end, size_t len, size_t align, int32_t type, off_t *phys )
{
    unsigned int i, run = 0, n = len >> PAGE_SHIFT;
    assert( n && !(len & (HOST_PAGE - 1)) );
    if (!end) end = (off_t)PHYS_PAGES << PAGE_SHIFT;  /* (the test's own calls: anywhere) */
    for (i = start >> PAGE_SHIFT; i < (unsigned int)(end >> PAGE_SHIFT); i++)
        if ((run = allocated[i] ? 0 : run + 1) == n)
        {
            for (unsigned int k = i + 1 - n; k <= i; k++) allocated[k] = 1, zero[k] = 0, owner[k] = allocations + 1;
            *phys = (off_t)(i + 1 - n) << PAGE_SHIFT;
            allocations++;
            free_phys -= n;
            return 0;
        }
    return -1;
}

int32_t sceKernelReleaseDirectMemory( off_t start, size_t len )
{
    assert( start >= 0 && !(start & (HOST_PAGE - 1)) && len && !(len & (HOST_PAGE - 1)) );
    for (unsigned int i = start >> PAGE_SHIFT; i < (start + len) >> PAGE_SHIFT; i++)
    {
        assert( i < PHYS_PAGES && allocated[i] && !mapped_at[i] );  /* ours, and nothing maps it */
        assert( owner[i] == owner[start >> PAGE_SHIFT] );
        allocated[i] = 0;
        free_phys++;
        released_pages++;
    }
    releases++;
    return 0;
}

static unsigned int next_va;
static int refuse = 1;  /* (during vm_init: its test of running code needs real memory) */
int32_t sceKernelReserveVirtualRange( void **addr, size_t len, int32_t flags, size_t alignment )
{
    if (refuse) return -1;
    if (flags & SCE_FIXED) return 0;
    *addr = (void *)(VA_BASE + ((uintptr_t)next_va << PAGE_SHIFT));
    next_va += len >> PAGE_SHIFT;
    assert( next_va <= VA_PAGES );
    return 0;
}

int32_t sceKernelMunmap( void *addr, size_t len )
{
    unsigned int first = ((uintptr_t)addr - VA_BASE) >> PAGE_SHIFT;
    for (unsigned int i = first; i < first + (len >> PAGE_SHIFT); i++)
        if (va_phys[i]) mapped_at[va_phys[i] - 1] = 0, va_phys[i] = 0;
    return 0;
}

/* (v01.60) pages the kernel doesn't map, as v01.59's first run on a console had it */
static unsigned char bad[PHYS_PAGES];
static unsigned int bad_count, map_refusals;

int32_t sceKernelMapDirectMemory( void **addr, size_t len, int32_t prot, int32_t flags, off_t phys, size_t align )
{
    unsigned int first = ((uintptr_t)*addr - VA_BASE) >> PAGE_SHIFT;
    if (bad_count)
        for (unsigned int i = 0; i < len >> PAGE_SHIFT; i++)
            if (bad[(phys >> PAGE_SHIFT) + i]) { map_refusals++; return (int32_t)0x8002000d; }
    for (unsigned int i = 0; i < len >> PAGE_SHIFT; i++)
    {
        const unsigned int p = (phys >> PAGE_SHIFT) + i;
        assert( p < PHYS_PAGES && allocated[p] && !mapped_at[p] && !va_phys[first + i] );
        assert( owner[p] == owner[phys >> PAGE_SHIFT] );
        mapped_at[p] = first + i + 1;
        va_phys[first + i] = p + 1;
        zero[p] = 0;
    }
    return 0;
}

int32_t sceKernelMprotect( const void *addr, size_t len, int32_t prot ) { return 0; }
int32_t sceKernelMapNamedSystemFlexibleMemory( void **a, size_t l, int32_t p, int32_t f, const char *n ) { abort(); }
int32_t sceKernelMapNamedFlexibleMemory( void **a, size_t l, int32_t p, int32_t f, const char *n ) { abort(); }
int32_t sceKernelAvailableFlexibleMemorySize( size_t *size ) { *size = 0; return 0; }

/* back_range clears what it maps: here that says which pages were cleared (no memory is behind these addresses) */
static void *test_memset( void *p, int c, size_t len )
{
    unsigned int first = ((uintptr_t)p - VA_BASE) >> PAGE_SHIFT;
    for (unsigned int i = 0; i < len >> PAGE_SHIFT; i++) assert( va_phys[first + i] ), zero[va_phys[first + i] - 1] = 1;
    return p;
}

static void check( void )
{
    unsigned int mapped = 0, used = 0, i;
    for (i = 0; i < PHYS_PAGES; i++) mapped += !!mapped_at[i], used += allocated[i];
    assert( mapped == backed_direct );
    /* what the app has allocated is mapped, in the free list, or the rest of the last chunk */
    assert( used == mapped + free_count + chunk_left + refused_count );
    assert( used + free_phys == PHYS_PAGES );
}

static void check_gpu( unsigned int theirs )  /* the same with theirs pages the GPU's */
{
    unsigned int mapped = 0, i;
    for (i = 0; i < PHYS_PAGES; i++) mapped += !!mapped_at[i];
    assert( mapped == backed_direct && PHYS_PAGES - free_phys == mapped + theirs + free_count + chunk_left + refused_count );
}

static unsigned int seed = 1;
static unsigned int rnd( unsigned int n ) { seed = seed * 1103515245u + 12345u; return (seed >> 8) % n; }

struct block { uintptr_t at; unsigned int pages; } blocks[400];

static int get( struct block *b, unsigned int pages )
{
    void *base = NULL;
    unsigned int i;
    if (next_va + pages > VA_PAGES) return -1;
    sceKernelReserveVirtualRange( &base, (size_t)pages << PAGE_SHIFT, 0, HOST_PAGE );
    b->at = (uintptr_t)base, b->pages = pages;
    assert( reserve_pages( b->at, b->at + ((uintptr_t)pages << PAGE_SHIFT) ) );
    if (!back_range( b->at, b->at + ((uintptr_t)pages << PAGE_SHIFT), PROT_READ | PROT_WRITE ))
    {
        release_range( b->at, b->at + ((uintptr_t)pages << PAGE_SHIFT) );
        b->pages = 0;
        return 0;
    }
    for (i = 0; i < pages; i++) assert( zero[va_phys[((b->at - VA_BASE) >> PAGE_SHIFT) + i] - 1] );
    return 1;
}

static void drop( struct block *b )
{
    if (b->pages) assert( !release_range( b->at, b->at + ((uintptr_t)b->pages << PAGE_SHIFT) ) );
    b->pages = 0;
}

/* The GPU's share runs out while the program holds freed memory: the GPU gets that, and the program still gets
 * memory afterwards, with the app's usual reserve. */
static void test_take_back( void )
{
    struct block small[300] = {{0}};
    off_t gpu[600], phys;
    unsigned int i, n = 0, got = 0, refused;

    direct_reserve = 256u << 20;
    for (i = 0; i < 60; i++) assert( get( &blocks[i], 256 ) == 1 );  /* 240 MiB */
    while (n < 600 && !sceKernelAllocateDirectMemory( 0, 0, 1 << 20, HOST_PAGE, 0, &gpu[n] )) n++;
    for (i = 0; i < 25; i++) drop( &blocks[i] );                     /* 100 MiB of it freed */
    assert( sceKernelAllocateDirectMemory( 0, 0, 8 << 20, HOST_PAGE, 0, &phys ) );
    assert( ac_ps4_reclaim_memory( 8 << 20 ) >= 80u << 20 );
    assert( !sceKernelAllocateDirectMemory( 0, 0, 8 << 20, HOST_PAGE, 0, &phys ) );
    check_gpu( n * 64 + 512 );
    for (i = 0; i < 300 && get( &small[i], 16 ) == 1; i++) got++;    /* 256 KiB at a time */
    printf( "after giving to the GPU: %u MiB more for the program\n", got / 4 );
    assert( got / 4 >= 55 );                                         /* 116 MiB held, 8 to the GPU, 32 left (v01.65) */
    check_gpu( n * 64 + 512 );
    for (i = 0; i < 300; i++) drop( &small[i] );
    /* and with everything else taken by the GPU, what it was left with is enough to go on */
    ac_ps4_reclaim_memory( 1 );
    while (n < 600 && !sceKernelAllocateDirectMemory( 0, 0, 1 << 20, HOST_PAGE, 0, &gpu[n] )) n++;
    assert( get( &small[0], 16 ) == 1 );
    drop( &small[0] );
    for (i = 0; i < 60; i++) drop( &blocks[i] );
    for (i = 0; i < n; i++) sceKernelReleaseDirectMemory( gpu[i], 1 << 20 );
    sceKernelReleaseDirectMemory( phys, 8 << 20 );
    ps4_vm_give_back( &refused );
    assert( !refused && free_phys == PHYS_PAGES && !backed_direct );
    trim_at = trim_pages;
    given_back = 0;
}

static void set_bad( unsigned int first, unsigned int n, int on )
{
    for (unsigned int i = first; i < first + n; i++) bad_count += on - bad[i], bad[i] = on;
}

/* (v01.60) Pages the kernel refuses: the program goes on with others, none is lost, and all go back at its end */
static void test_refused( void )
{
    unsigned int i, refused, k;

    /* a run in the middle of what is taken next, one page, every other page, and a chunk's last ones */
    assert( get( &blocks[0], 64 ) == 1 );
    k = chunk_next;
    set_bad( k + 3, 5, 1 ), set_bad( k + 40, 1, 1 ), set_bad( k + chunk_left - 23, 23, 1 );
    for (i = 100; i < 160; i += 2) set_bad( k + i, 1, 1 );
    for (i = 1; i < 60; i++) assert( get( &blocks[i], 1 + i * 7 % 200 ) == 1 );
    check();
    assert( refused_count == 5 + 1 + 23 + 30 && map_refusals );
    for (i = 0; i < 60; i++) drop( &blocks[i] );
    check();
    /* everything refused: no memory, not for ever, and it works again once the kernel maps */
    set_bad( 0, PHYS_PAGES, 1 );
    map_refusals = 0;
    for (i = 0; i < 5; i++) assert( !get( &blocks[0], 300 ) );
    assert( map_refusals < 2 * REFUSED_MAX );
    check();
    set_bad( 0, PHYS_PAGES, 0 );
    assert( get( &blocks[0], 300 ) == 1 );
    check();
    drop( &blocks[0] );
    ps4_vm_give_back( &refused );
    assert( !refused && !refused_count && free_phys == PHYS_PAGES && !backed_direct );
    printf( "refused pages: others taken, all given back\n" );
}

int main( void )
{
    unsigned int i, refused, round, failed = 0;
    unsigned long long back;

    pthread_once( &vm_once, vm_init );
    refuse = 0;
    check();
    test_take_back();
    next_va = 0;
    test_refused();
    next_va = 0;
    direct_reserve = 32u << 20;

    /* a loading peak, then most of it freed: the GPU gets it without asking */
    for (i = 0; i < 100; i++) assert( get( &blocks[i], 256 ) == 1 );  /* 400 MiB */
    check();
    for (i = 0; i < 95; i++) drop( &blocks[i] );
    check();
    printf( "after a 400 MiB peak: %u MiB free for the GPU, %u MiB kept\n", free_phys >> 6, free_count >> 6 );
    assert( free_count <= trim_pages && free_phys >= (512 - 20 - 128 - 64) << 6 );
    /* the driver asks: everything not in use */
    back = ac_ps4_reclaim_memory( 1 << 20 );
    check();
    assert( back && free_count + chunk_left == KEEP_PAGES && free_phys == PHYS_PAGES - 5 * 256 - KEEP_PAGES );
    assert( !ac_ps4_reclaim_memory( 1 << 20 ) );
    for (i = 95; i < 100; i++) drop( &blocks[i] );

    /* the GPU's allocations among them cut the memory in pieces: smaller chunks, slots used again */
    for (round = 0; round < 60000; round++)
    {
        struct block *b = &blocks[rnd( 400 )];
        static off_t gpu[64];
        static size_t gpu_len[64];
        const unsigned int g = rnd( 64 );

        if (next_va > VA_PAGES - 4096)
        {
            for (i = 0; i < 400; i++) drop( &blocks[i] );
            next_va = 0;
        }
        if (b->pages) drop( b );
        else if (!get( b, 1 + rnd( rnd( 8 ) ? 40 : 700 ) )) failed++;
        if (!rnd( 4 ))
        {
            if (gpu_len[g])
            {
                sceKernelReleaseDirectMemory( gpu[g], gpu_len[g] );
                gpu_len[g] = 0;
            }
            else
            {
                size_t len = (size_t)(1 + rnd( 600 )) << PAGE_SHIFT;
                if (!sceKernelAllocateDirectMemory( 0, 0, len, HOST_PAGE, 0, &gpu[g] ) ||
                    (ac_ps4_reclaim_memory( len ) && !sceKernelAllocateDirectMemory( 0, 0, len, HOST_PAGE, 0, &gpu[g] )))
                    gpu_len[g] = len;
            }
        }
        if (round % 16 == 0)
        {
            unsigned int mapped = 0, k, theirs = 0;
            for (k = 0; k < PHYS_PAGES; k++) mapped += !!mapped_at[k];
            for (k = 0; k < 64; k++) theirs += gpu_len[k] >> PAGE_SHIFT;
            assert( mapped == backed_direct );
            assert( PHYS_PAGES - free_phys == mapped + theirs + free_count + chunk_left + refused_count );
        }
        if (round == 59999)
            for (i = 0; i < 64; i++) if (gpu_len[i]) sceKernelReleaseDirectMemory( gpu[i], gpu_len[i] );
    }
    printf( "%u rounds: %lu chunks, %lu releases (%lu MiB), %u requests refused\n", round, allocations,
            releases, released_pages >> 6, failed );
    check();
    assert( !failed );  /* (v01.65: up to v01.64 thousands were, with over 100 MiB free: pieces_last) */

    /* the end: everything freed goes back */
    for (i = 0; i < 400; i++) drop( &blocks[i] );
    ps4_vm_give_back( &refused );
    assert( !refused && free_phys == PHYS_PAGES && !backed_direct );

    /* off: as up to v01.52 */
    trim_pages = trim_at = 0;
    next_va = 0;
    released_pages = 0;
    for (i = 0; i < 80; i++) assert( get( &blocks[i], 256 ) == 1 );
    for (i = 0; i < 80; i++) drop( &blocks[i] );
    assert( !released_pages && free_count == 80 * 256 );
    puts( "memory given back: ok" );
    return 0;
}
