"""Stress the PS4 trace reader against device destruction using host mutexes and ASan."""
import pathlib
import subprocess
import tempfile

src = pathlib.Path.home() / "wineps4-build/src/mesa-gl/src/amd/common/ac_ps4_drm.c"
code = src.read_text()
start = code.index("static volatile const uint32_t *ps4_trace_id;")
end = code.index("static void\nps4_progress(", start)
test = """
#include <assert.h>
#include <stdlib.h>
#include <stdint.h>
#include <stdbool.h>
#include <pthread.h>
#include <stdatomic.h>
#define simple_mtx_t pthread_mutex_t
#define simple_mtx_lock pthread_mutex_lock
#define simple_mtx_unlock pthread_mutex_unlock
#define SIMPLE_MTX_INITIALIZER PTHREAD_MUTEX_INITIALIZER
""" + code[start:end] + """
static atomic_bool stop;
static void *sample(void *arg) {
    while (!atomic_load(&stop)) {
        uint32_t id = ps4_read_trace_id();
        assert(id == 0 || id == 23 || id == 24);
    }
    return NULL;
}
int main(void) {
    pthread_t worker;
    assert(!pthread_create(&worker, NULL, sample, NULL));
    for (int i = 0; i < 50000; ++i) {
        uint32_t *a = malloc(sizeof(*a)), *b = malloc(sizeof(*b));
        *a = 23;
        *b = 24;
        ac_ps4_set_trace_id(a, true);
        ac_ps4_set_trace_id(b, true);
        ac_ps4_set_trace_id(a, false);
        free(a);
        assert(ps4_read_trace_id() == 24);
        ac_ps4_set_trace_id(b, false);
        free(b);
        assert(ps4_read_trace_id() == 0);
    }
    atomic_store(&stop, true);
    assert(!pthread_join(worker, NULL));
}
"""
with tempfile.TemporaryDirectory() as tmp:
    exe = pathlib.Path(tmp) / "trace"
    subprocess.run(["clang", "-O1", "-pthread", "-fsanitize=address,undefined",
                    "-x", "c", "-", "-o", exe], input=test, text=True, check=True)
    subprocess.run([exe], check=True)
