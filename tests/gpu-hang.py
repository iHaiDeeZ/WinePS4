"""The GPU hang watch's decision (ps4_hang_turn, from the patched Mesa source) and the raster setup's map. Run in WSL."""
import pathlib
import re
import subprocess
import tempfile

patch = (pathlib.Path(__file__).resolve().parent.parent / "patches/mesa-ps4-hang.patch").read_text()
added = "\n".join(l[1:] for l in patch.split("\n") if l.startswith("+") and not l.startswith("+++"))
start = added.index("struct ps4_hang_state {")
end = added.index("static void *\nps4_hang_report_thread", start)
test = """
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
""" + added[start:end] + """
int main(void)
{
   const unsigned limit = 20;
   struct ps4_hang_state s = {0};
   /* nothing submitted, then idle after work: never a hang */
   for (int i = 0; i < 1000; i++) assert(!ps4_hang_turn(&s, 0, 0, limit));
   for (int i = 0; i < 1000; i++) assert(!ps4_hang_turn(&s, 10, 10, limit));
   /* new work after a long idle time starts from zero turns */
   for (int i = 0; i < 19; i++) assert(!ps4_hang_turn(&s, 10, 11, limit));
   assert(!ps4_hang_turn(&s, 11, 11, limit));
   /* slow but moving: one submission in 1.9 s each, always more queued */
   for (uint64_t done = 11; done < 200; done++)
      for (int i = 0; i < 19; i++) assert(!ps4_hang_turn(&s, done, done + 13, limit));
   /* the very first submission hangs: 20 turns */
   s = (struct ps4_hang_state){0};
   int turns = 0;
   assert(!ps4_hang_turn(&s, 0, 0, limit));
   while (!ps4_hang_turn(&s, 0, 1, limit)) turns++;
   assert(turns == 19);
   /* v01.51's: 6400 done, 6413 submitted, seen first while it already stands */
   s = (struct ps4_hang_state){0};
   turns = 0;
   while (!ps4_hang_turn(&s, 6400, 6413, limit)) turns++;
   assert(turns == 20);
   /* the kernel took nothing past what is done (a submission waits in the queue): not a hang */
   s = (struct ps4_hang_state){0};
   for (int i = 0; i < 1000; i++) assert(!ps4_hang_turn(&s, 5, 5, limit));
   puts("hang watch: ok");
   return 0;
}
"""
with tempfile.TemporaryDirectory() as tmp:
    exe = pathlib.Path(tmp) / "hang"
    subprocess.run(["clang", "-O1", "-Wall", "-Werror", "-fsanitize=address,undefined", "-x", "c", "-", "-o", exe],
                   input=test, text=True, check=True)
    subprocess.run([exe], check=True)


# PA_SC_RASTER_CONFIG's fields (Mesa's registers, GFX7): which of the 2 engines x 2 packers x 2 render backends
# the value can reach. A map of 0 always picks the first of a pair, 3 the second, 1 and 2 both.
def reached(value):
    both = lambda m: {0: {0}, 3: {1}}.get(m, {0, 1})
    rb = [both(value & 3), both(value >> 2 & 3)]
    return {(se, pkr, b) for se in both(value >> 24 & 3) for pkr in both(value >> 8 & 3) for b in rb[pkr]}


new = int(re.search(r"raster_config = (0x[0-9a-f]+);", added).group(1), 16)
print(f"raster setup: before {len(reached(0x16000012))} of 8 render backends, now {len(reached(new))} of 8")
assert len(reached(0x16000012)) == 4 and len(reached(new)) == 8
