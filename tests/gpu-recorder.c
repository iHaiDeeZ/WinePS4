/* Host test of the GPU hang trace and the flight recorder (v01.58): the whole of Mesa's PS4 layer (ac_ps4_drm.c, named
 * by SOURCE) with the PS4's calls stubbed, a GPU that is a counter, and a command stream of the size of GTA IV's in the
 * city: 36 KiB of commands, 320 draws that each point at 1 KiB. Built and run by gpu-recorder.py. */
#include "ac_linux_drm.h"
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static unsigned long opens, writes, written;
static const char *home;  /* in place of /data/Crema */

static const char *here(const char *path)
{
   static __thread char out[512];
   if (strncmp(path, "/data/Crema", 11))
      return path;
   snprintf(out, sizeof(out), "%s%s", home, path + 11);
   return out;
}
static int test_open(const char *path, int flags, int mode)
{
   __atomic_add_fetch(&opens, 1, __ATOMIC_RELAXED);
   return open(here(path), flags, mode);
}
static FILE *test_fopen(const char *path, const char *mode)
{
   __atomic_add_fetch(&opens, 1, __ATOMIC_RELAXED);
   return fopen(here(path), mode);
}
static ssize_t test_write(int fd, const void *p, size_t n)
{
   __atomic_add_fetch(&writes, 1, __ATOMIC_RELAXED);
   __atomic_add_fetch(&written, n, __ATOMIC_RELAXED);
   return write(fd, p, n);
}
static int test_mkdir(const char *path, int mode) { return mkdir(here(path), mode); }
#define open test_open
#define fopen test_fopen
#define write test_write
#define mkdir test_mkdir
#include SOURCE
#undef open
#undef fopen
#undef write
#undef mkdir

#define BASE ((uint8_t *)0x4300000000)
#define SIZE (64u << 20)
#define COMMANDS (BASE + (16u << 20))
#define BLOCKS (BASE + (32u << 20))
#define CODE (BASE + (48u << 20))
#define DRAWS 320
#define STREAM_DW 9216

int sceKernelVirtualQuery(const void *p, int flags, struct ps4_vq_info *info, size_t size)
{
   if ((uint8_t *)p < BASE || (uint8_t *)p >= BASE + SIZE)
      return -1;
   info->start = BASE;
   info->end = BASE + SIZE;
   info->is_direct = 1;
   return 0;
}
int sceKernelUsleep(unsigned us) { return usleep(us); }
int sceKernelDebugOutText(int channel, const char *text) { return 0; }
int sceKernelWaitEqueue(void *eq, void *events, int num, int *out, unsigned *timeout_us) { return usleep(100); }
void ps4_boost_thread(void) {}
void ps4_boot_trace(const char *stage) {}
const char *debug_get_option_cached(const char *name, const char *none) { return none; }
bool debug_parse_bool_option(const char *value, bool none) { return false; } /* (no colours) */
int sceKernelMunmap(void *p, size_t len) { return 0; }
int sceKernelReleaseDirectMemory(off_t start, size_t len) { return 0; }
int sceKernelReserveVirtualRange(void **p, size_t len, int flags, size_t align) { return -1; }
void util_vma_heap_free(struct util_vma_heap *heap, uint64_t at, uint64_t size) {}
int futex_wake(uint32_t *at, int32_t count) { return 0; }
int futex_wait(uint32_t *at, int32_t value, const struct timespec *timeout) { return usleep(50); }
int64_t os_time_get_nano(void)
{
   struct timespec t;
   clock_gettime(CLOCK_MONOTONIC, &t);
   return t.tv_sec * 1000000000ll + t.tv_nsec;
}
const char *ac_get_ip_type_string(const struct radeon_info *info, enum amd_ip_type type) { return "GFX"; }
void *_mesa_hash_table_search(void *table, const void *key) { return NULL; }
void ac_vcn_enc_init_cmds(void *cmds, int version) {}
static volatile int ended;
#ifdef WATCH
void ac_ps4_gpu_hung(uint64_t completed, uint64_t submitted)
{
   printf("ended completed %llu submitted %llu\n", (unsigned long long)completed, (unsigned long long)submitted);
   ended = 1;
}
#endif

static ac_drm_device *device;
static uint64_t hang_at = ~0ull, handed;
static volatile uint32_t *trace_id;
static unsigned stopped_at = 77, stopped_number = 77; /* the mark in memory at the hang */

static int gpu_submit(uint32_t count, void *dcb[], uint32_t *sizes, void *ccb[], uint32_t *ccb_sizes)
{
   if (++handed == hang_at) {
      trace_id[0] = stopped_at;
      trace_id[1] = stopped_number;
   }
   if (handed < hang_at) {
      trace_id[0] = trace_id[1] = DRAWS;
      __atomic_store_n(device->fence, handed, __ATOMIC_RELEASE);
   }
   return 0;
}
static int gpu_done(void) { return 0; }

static uint32_t *packet(uint32_t *cs, unsigned op, unsigned body, ...)
{
   va_list ap;
   *cs++ = 3u << 30 | (body - 1) << 16 | op << 8;
   va_start(ap, body);
   while (body--)
      *cs++ = va_arg(ap, unsigned);
   va_end(ap);
   return cs;
}

/* a command buffer: its ids start at 1, its marks' own numbers behind `number`; it can chain to the next */
static void stream(uint32_t *cs, unsigned dw, unsigned draws, unsigned number, uint32_t *next, unsigned next_dw)
{
   uint32_t *const end = cs + dw;
   for (unsigned i = 0; i < draws; i++) {
      const uint64_t block = (uintptr_t)BLOCKS + i * 1024, code = (uintptr_t)CODE + i % 40 * 16384, id = (uintptr_t)trace_id;
      cs = packet(cs, 0x76, 2, 0x8, (unsigned)(code >> 8));                              /* the pixel shader */
      cs = packet(cs, 0x76, 3, 0xc, (unsigned)block, (unsigned)(block >> 32));           /* its user data */
      cs = packet(cs, 0x2d, 2, 3, 2);                                                    /* DRAW_INDEX_AUTO */
      cs = packet(cs, 0x37, 5, 5u << 8 | 1u << 20, (unsigned)id, (unsigned)(id >> 32), i + 1, number + i + 1); /* the mark */
      cs = packet(cs, 0x10, 1, 0xcafe0000u | (i + 1));
   }
   while (end - cs > 1000) {
      cs = packet(cs, 0x10, 1, 0);
      cs[-2] = 3u << 30 | 998u << 16 | 0x10 << 8;
      cs += 998;
   }
   while (cs < end - 4)
      *cs++ = 0x80000000;
   if (next)
      packet(cs, 0x3f, 3, (unsigned)(uintptr_t)next, (unsigned)((uintptr_t)next >> 32), next_dw | 1u << 20);
   else
      cs[0] = cs[1] = cs[2] = cs[3] = 0x80000000;
}

static bool after_hang; /* the submission after the hung one has commands of its own */
static uint64_t handed_over;
static unsigned before; /* small command streams in front of the main one */
static uint64_t submit(void)
{
   struct drm_amdgpu_cs_chunk_ib ib[16];
   struct drm_amdgpu_cs_chunk chunk[16];
   for (unsigned i = 0; i <= before; i++) {
      uint32_t *cs = (uint32_t *)(COMMANDS + (1u << 20) + i * 256);
      packet(cs, 0x10, 7, i, 0, 0, 0, 0, 0, 0);
      ib[i] = (struct drm_amdgpu_cs_chunk_ib){.va_start = (uintptr_t)(i < before ? (uint8_t *)cs : after_hang && handed_over == hang_at ? COMMANDS + (4u << 20) : COMMANDS),
                                              .ib_bytes = i < before ? 32 : STREAM_DW * 4, .ip_type = AMDGPU_HW_IP_GFX};
      chunk[i] = (struct drm_amdgpu_cs_chunk){AMDGPU_CHUNK_ID_IB, sizeof(ib[0]) / 4, (uintptr_t)&ib[i]};
   }
   uint64_t seq = 0;
   handed_over++;
   assert(!ac_drm_cs_submit_raw2(device, 0, 0, before + 1, chunk, &seq));
   return seq;
}
static void finished(uint64_t seq)
{
   while (ps4_completed(device) < seq)
      ;
}
static double now(void)
{
   struct timespec t;
   clock_gettime(CLOCK_MONOTONIC, &t);
   return t.tv_sec * 1e6 + t.tv_nsec / 1e3;
}

static int larger(const void *a, const void *b) { return *(double *)a < *(double *)b ? -1 : *(double *)a > *(double *)b; }

static void *holder(void *arg)
{
   simple_mtx_lock(&device->lock);
   return NULL;
}

/* <folder> <submissions> [the submission that hangs] [how: chained, earlier, next, waited, held, device] */
int main(int argc, char **argv)
{
   home = argv[1];
   assert(mmap(BASE, SIZE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0) == BASE);
   device = calloc(1, sizeof(*device));
   simple_mtx_init(&device->lock, mtx_plain);
   device->submit = gpu_submit;
   device->submit_done = gpu_done;
   device->va_start = (uintptr_t)BASE;
   device->va32_start = 0x4200000000;
   device->fence = (volatile uint64_t *)BASE;
   device->fence_ibs = (uint32_t *)(BASE + 256);
   trace_id = (volatile uint32_t *)(BASE + (1u << 20));
   struct amdgpu_bo all = {.handle = 1, .size = SIZE, .cpu = BASE, .last_va = (uintptr_t)BASE};
   struct amdgpu_bo *table[] = {NULL, &all};
   device->bos = table;
   device->num_bos = 2;
   for (unsigned i = 0; i < 40; i++)
      memset(CODE + i * 16384, i + 1, 16384);
   const char *how = argc > 4 ? argv[4] : "";
   stream((uint32_t *)COMMANDS, STREAM_DW, DRAWS, 0, NULL, 0);
   if (!strcmp(how, "chained")) { /* 11 streams, the last of 3 command buffers chained: it stops in the third */
      uint32_t *second = (uint32_t *)(COMMANDS + (2u << 20)), *third = (uint32_t *)(COMMANDS + (3u << 20));
      before = 10;
      stream((uint32_t *)COMMANDS, STREAM_DW, 200, 0, second, 2048);
      stream(second, 2048, 50, 200, third, 4096);
      stream(third, 4096, 100, 250, NULL, 0);
      stopped_number = 250 + 77;
   }
   if (!strcmp(how, "next")) { /* without RADV_PS4_TRACE_WAIT: the GPU's front end is in the next submission already */
      after_hang = true;
      stream((uint32_t *)(COMMANDS + (4u << 20)), STREAM_DW, DRAWS, 1000, NULL, 0);
      stopped_number = 1077;
   }
   if (!strcmp(how, "earlier")) { /* before its first draw: the mark in memory is an earlier submission's */
      stopped_at = 28;
      stopped_number = 9028;
   }
   ps4_vq_ok = true;
   ps4_last_device = ps4_fault_dev = device;
   simple_mtx_lock(&device->lock);
   ps4_record(device, 'M', &all, all.last_va, all.size);
   simple_mtx_unlock(&device->lock);

   ps4_start_flight_recorder(device);
   ac_ps4_set_trace_id(trace_id, true);
   if (!strcmp(how, "device")) { /* a second Vulkan device of the process came and went */
      static uint32_t other[2] = {5, 5};
      ac_ps4_set_trace_id(other, true);
      ac_ps4_set_trace_id(other, false);
   }
#ifdef OLD
   const bool marks = getenv("RADV_PS4_TRACE") != NULL; /* radv_device.c's os_get_option */
#else
   const bool marks = ac_ps4_hang_trace();
#endif
   printf("marks %d recorder %d\n", marks, ps4_progress_fd >= 0);
   if (argc > 3) {
      hang_at = atoi(argv[3]);
      ps4_start_hang_watch(device);
   }
   /* (the first 40 are logged each, and every 1000th, with or without a switch) */
   const unsigned count = atoi(argv[2]);
   assert(count < 1000);
   unsigned i;
   for (i = 1; i <= 40; i++)
      finished(submit());
   if (!strcmp(how, "waited")) /* a thread that waited 2 s for something else: no hang, and a report */
      ps4_report_hang(device, ps4_completed(device) + 1);
   opens = writes = written = 0;
   static double each[1000];
   unsigned n = 0;
   for (; i <= count; i++) {
      const double t = now();
      const uint64_t seq = submit();
      each[n++] = now() - t;
      if (seq < hang_at)
         finished(seq);
   }
   qsort(each, n, sizeof(each[0]), larger); /* (the middle one is told) */
   printf("each %.1f us opens %.2f writes %.1f KiB %.1f\n", each[n / 2], (double)opens / (count - 40),
          (double)writes / (count - 40), written / 1024.0 / (count - 40));
   if (argc > 3) {
      const double t = now();
      if (!strcmp(how, "held")) {
         pthread_t thread;
         pthread_create(&thread, NULL, holder, NULL);
      }
      while (!ended && now() - t < 8e6)
         usleep(10000);
      assert(ended);
   }
   fflush(stdout);
   _exit(0);
}
