/* Host test of WinePS4's memory layer (v01.57): memory a program decommits, or lays a file's view over, has to
 * stay taken while that is done. Other threads map memory where the kernel first finds room, as the PS4's does
 * for thread stacks, the heap and the GPU driver; none may land in the program's own ranges, nor lose what it
 * mapped. The kernel is Linux's, with a pause after each unmap. From the repository root in WSL:
 * clang -O1 -g -ffunction-sections -fdata-sections -Wl,--gc-sections tests/vm-hole.c -o /tmp/wineps4-vm-hole \
 *     -lpthread && /tmp/wineps4-vm-hole; WINEPS4_VM_REPLACE=0 /tmp/wineps4-vm-hole (as before: loses memory) */
#define _GNU_SOURCE
#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include "../port/ps4_wine_vm.c"

#define PHYS     ((size_t)512 << 20)
#define VA_BASE  ((uintptr_t)0x2000000000)
#define VA_SIZE  ((uintptr_t)1 << 30)
int ps4_outside_process;
static int phys_fd = -1;
static off_t phys_next;
static volatile int stop, lost, taken;

static void *first_fit( size_t len, int prot, int flags, int fd, off_t offset )
{
    uintptr_t at;
    for (at = VA_BASE; at < VA_BASE + VA_SIZE; at += HOST_PAGE)
    {
        void *p = mmap( (void *)at, len, prot, flags | MAP_FIXED_NOREPLACE, fd, offset );
        if (p != MAP_FAILED) return p;
    }
    return MAP_FAILED;
}

void *__real_mmap( void *addr, size_t len, int prot, int flags, int fd, off_t offset ) { return mmap( addr, len, prot, flags, fd, offset ); }
size_t sceKernelGetDirectMemorySize( void ) { return PHYS; }
int32_t sceKernelAvailableDirectMemorySize( off_t start, off_t end, size_t align, off_t *at, size_t *size )
{
    *at = phys_next;
    *size = PHYS - phys_next;
    return 0;
}
int32_t sceKernelAllocateDirectMemory( off_t start, off_t end, size_t len, size_t align, int32_t type, off_t *phys )
{
    if (phys_fd < 0) phys_fd = memfd_create( "direct", 0 ), (void)!ftruncate( phys_fd, PHYS );
    if (phys_next + len > PHYS) return -1;
    *phys = phys_next;
    phys_next += len;
    return 0;
}
int32_t sceKernelReleaseDirectMemory( off_t start, size_t len ) { return -1; }  /* (the test keeps it all) */
int32_t sceKernelReserveVirtualRange( void **addr, size_t len, int32_t flags, size_t alignment )
{
    const int f = MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE;
    void *p = flags & SCE_FIXED ? mmap( *addr, len, PROT_NONE, f | MAP_FIXED, -1, 0 ) :
              (uintptr_t)*addr >= VA_BASE + VA_SIZE ? *addr : first_fit( len, PROT_NONE, f, -1, 0 );
    if (p == MAP_FAILED) return -1;
    *addr = p;
    return 0;
}
int32_t sceKernelMunmap( void *addr, size_t len )
{
    if ((uintptr_t)addr >= VA_BASE + VA_SIZE) return 0;
    if (munmap( addr, len )) return -1;
    usleep( 20 );
    return 0;
}
int32_t sceKernelMapDirectMemory( void **addr, size_t len, int32_t prot, int32_t flags, off_t phys, size_t align )
{
    void *p = mmap( *addr, len, prot, MAP_SHARED | (flags & SCE_FIXED ? MAP_FIXED : 0), phys_fd, phys );
    if (p == MAP_FAILED) return -1;
    *addr = p;
    return 0;
}
int32_t sceKernelMprotect( const void *addr, size_t len, int32_t prot ) { return mprotect( (void *)addr, len, prot ); }
int32_t sceKernelMapNamedSystemFlexibleMemory( void **a, size_t l, int32_t p, int32_t f, const char *n ) { abort(); }
int32_t sceKernelMapNamedFlexibleMemory( void **a, size_t l, int32_t p, int32_t f, const char *n ) { abort(); }
int32_t sceKernelAvailableFlexibleMemorySize( size_t *size ) { *size = 0; return 0; }

/* memory the kernel places: it has to stay as it was written, and out of the program's range */
static uintptr_t program, program_size;
static void *mapper( void *arg )
{
    while (!stop)
    {
        volatile uint64_t *p = first_fit( 4 * HOST_PAGE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0 );
        const uint64_t stamp = (uintptr_t)p ^ (uintptr_t)arg;
        int pipes[2];

        if (p == MAP_FAILED) abort();
        if ((uintptr_t)p >= program && (uintptr_t)p < program + program_size) taken++;
        if (pipe( pipes )) abort();
        /* (written and read by the kernel: a page that is gone is an error, not a fault) */
        if (write( pipes[1], &stamp, 8 ) != 8 || read( pipes[0], (void *)p, 8 ) != 8) lost++;
        else
        {
            uint64_t back = 0;
            usleep( 200 );
            if (write( pipes[1], (void *)p, 8 ) != 8 || read( pipes[0], &back, 8 ) != 8 || back != stamp) lost++;
        }
        close( pipes[0] );
        close( pipes[1] );
        munmap( (void *)p, 4 * HOST_PAGE );
    }
    return NULL;
}

static void gone( int sig )
{
    static const char msg[] = "vm-hole: FAILED: the program's own memory is gone (another thread's was in its place)\n";
    (void)!write( 1, msg, sizeof(msg) - 1 );
    _exit( 1 );
}

int main( void )
{
    enum { BLOCK = 4 * HOST_PAGE, BLOCKS = 64 };
    pthread_t threads[4];
    unsigned int i;
    int fd = memfd_create( "file", 0 );
    char *p;

    (void)!ftruncate( fd, BLOCK );
    program_size = BLOCK * BLOCKS;
    p = vm_mmap( NULL, program_size, PROT_NONE, MAP_PRIVATE | MAP_ANON, -1, 0 );
    if (p == MAP_FAILED) return 2;
    program = (uintptr_t)p;
    signal( SIGSEGV, gone );
    signal( SIGBUS, gone );
    for (i = 0; i < 4; i++) pthread_create( &threads[i], NULL, mapper, (void *)(uintptr_t)i );
    for (i = 0; i < 20000; i++)
    {
        char *q = p + (i * 7 % BLOCKS) * (size_t)BLOCK;
        if (vm_mprotect( q, BLOCK, PROT_READ | PROT_WRITE )) return 2;              /* commit */
        if (i % 4)
        {
            if (q[0] || q[BLOCK - 1]) { printf( "memory given back came again with its contents\n" ); return 1; }
            memset( q, 0x55, BLOCK );
        }
        else if (vm_mmap( q, BLOCK, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, fd, 0 ) != q) return 2;
        if (vm_mmap( q, BLOCK, PROT_NONE, MAP_PRIVATE | MAP_ANON | MAP_FIXED, -1, 0 ) != q) return 2;  /* decommit */
    }
    stop = 1;
    for (i = 0; i < 4; i++) pthread_join( threads[i], NULL );
    printf( "vm-hole (%s): 20000 blocks given back: other threads' memory was put in their place %d times, and lost %d times; "
            "%llu MiB taken\n", replace_in_place ? "replaced in place" : "unmapped first", taken, lost,
            (unsigned long long)phys_next >> 20 );
    return taken || lost;
}
