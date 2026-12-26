#!/usr/bin/env python3
"""The frame rate report's blocks of a wine.log (Settings > Diagnostics > Frame rate report) as a table over time.

  python3 scripts/frame-report.py wine.log                      the table, then what the main thread's frame goes to
  python3 scripts/frame-report.py wine.log --from 330 --to 450  only the blocks of those seconds of the log
  python3 scripts/frame-report.py wine.log --elf <build>/wineps4      names for "unix+..." (the ELF of that very build)
  python3 scripts/frame-report.py wine.log --thread Foreground  another thread's places (a part of its name, or its id)

Each block is 10 s. ms are a frame's: cpu, ready (no core free) and wait add up to the frame's time. The main thread's
places are from the lines written once a minute (about 100 places of six blocks together); the blocks without them, and
another thread's, from each block's 25 with the most samples: a place in few of those had more than it counts here."""
import argparse
import bisect
import re
import subprocess
import sys

HEAD = re.compile(r'(?:\[ *([\d.]+)\] .*?)?frame report (\d+) of (.+?) \(pid (\d+)\): ([\d.]+) s, (\d+) frames, ([\d.]+) a second, '
                  r'([\d.]+) ms a frame, the longest (\d+) ms(?:; GPU ([\d.]+) ms a frame)?; ([\d.]+) page faults a frame, '
                  r'([\d.]+) from the disk; ([\d.]+) switches, ([\d.]+) forced; every thread: ([\d.]+) ms of CPU, ([\d.]+) crossings')
PART = re.compile(r'fr(\d+)\.(\d+) ([txscmr]) (\d+)(?: ([^:]*))?: (.*)')
TIMES = re.compile(r'cpu ([\d.]+) ready ([\d.]+) wait ([\d.]+)(?: \((.*)\))?')
# the PS4's kernel calls a program makes most (FreeBSD's numbers; from 532 the PS4's own)
CALLS = {3: 'read', 4: 'write', 5: 'open', 6: 'close', 20: 'getpid', 27: 'recvmsg', 28: 'sendmsg', 54: 'ioctl', 73: 'munmap', 74: 'mprotect',
         75: 'madvise', 93: 'select', 116: 'gettimeofday', 133: 'sendto', 29: 'recvfrom', 165: 'sysarch', 202: 'sysctl', 209: 'poll',
         232: 'clock_gettime', 240: 'nanosleep', 331: 'sched_yield', 340: 'sigprocmask', 363: 'kevent', 417: 'sigreturn', 432: 'thr_self',
         433: 'thr_kill', 454: '_umtx_op', 466: 'rtprio_thread', 475: 'pread', 476: 'pwrite', 477: 'mmap', 478: 'lseek', 548: 'batch_map'}


def pairs(text):
    """"a 1.0, b 2.0": [('a', [1.0]), ...]; a line cut off in the middle loses its last entry"""
    out = []
    for item in text.split(', '):
        words = item.split()
        try:
            out.append((words[0], [float(w) for w in words[1:]]))
        except (IndexError, ValueError):
            pass
    return out


def read(lines):
    blocks, by_tag = [], {}
    for line in lines:
        if 'frame report ' in line:
            m = HEAD.search(line)
            if m:
                g = m.groups()
                b = {'at': float(g[0] or int(g[1]) * float(g[4])), 'number': int(g[1]), 'program': g[2], 'pid': int(g[3]), 'seconds': float(g[4]), 'frames': int(g[5]),
                     'fps': float(g[6]), 'ms': float(g[7]), 'longest': int(g[8]), 'gpu': float(g[9]) if g[9] else None, 'faults': float(g[10]),
                     'disk': float(g[11]), 'switches': float(g[12]), 'forced': float(g[13]), 'cpu': float(g[14]), 'crossings': float(g[15]),
                     'threads': [], 'x': {}, 's': {}, 'c': {}, 'm': {}, 'r': {}}
                blocks.append(b)
                by_tag[(b['pid'], b['number'])] = b
            continue
        m = PART.search(line) if ' fr' in line else None
        if not m or (int(m[1]), int(m[2])) not in by_tag:
            continue
        b, tid = by_tag[(int(m[1]), int(m[2]))], int(m[4])
        if m[3] == 't':
            t = TIMES.match(m[6])
            if t:
                name = m[5] or ''
                b['threads'].append({'tid': tid, 'main': name.endswith(', main'), 'name': name.split(',')[0], 'cpu': float(t[1]),
                                     'ready': float(t[2]), 'wait': float(t[3]), 'waits': pairs(t[4] or '')})
        elif m[3] == 'x':  # "145.2 crossings 5.10 ms: name count ms, ..."; the total first
            total, _, rest = (m[5] + ': ' + m[6] if m[5] else m[6]).partition(' ms')
            words = total.split()
            b['x'][tid] = (float(words[0]), float(words[2]), pairs(rest.lstrip(': ')))
        elif m[3] == 's':
            count = re.search(r'(\d+) samples', line)
            b['s'][tid] = (int(count[1]) if count else 0, dict((k, v[0]) for k, v in pairs(re.sub(r' (?=[a-z])', ', ', m[6])) if v))
        else:
            b[m[3]].setdefault(tid, []).extend((k, v[0]) for k, v in pairs(m[6]) if v)
    return blocks


class Symbols:
    def __init__(self, elf, nm):
        out = subprocess.run([nm, '-n', '-C', elf], capture_output=True, text=True, check=True).stdout
        table = [(int(p[0], 16), p[2]) for p in (l.split(None, 2) for l in out.splitlines()) if len(p) == 3 and p[1] in 'tTwWiV']
        base = [a for a, n in table if n == '__text_start']
        if not base:
            for l in out.splitlines():
                if l.endswith(' __text_start'):
                    base = [int(l.split()[0], 16)]
        if not base:
            sys.exit(f'{elf}: no __text_start (stripped?)')
        self.base, self.at, self.names = base[0], [a for a, n in table], [n for a, n in table]

    def name(self, offset):
        i = bisect.bisect_right(self.at, self.base + offset) - 1
        return self.names[i] if i >= 0 else None


def label(place, symbols):
    m = re.match(r'(sys:)?unix([+~])([0-9a-f]+)$', place)
    if m and symbols:
        name = symbols.name(int(m[3], 16) + (15 if m[2] == '~' else 0))
        if name:  # (~: one of several places of a function without bounds: only its name, they are added up)
            return f'{m[1] or ""}{name}' + (f' ({place})' if m[2] == '+' else '')
        return place
    m = re.match(r'sys(\d+)$', place)
    return f'{place} ({CALLS[int(m[1])]})' if m and int(m[1]) in CALLS else place


def pick(b, wanted):
    """the block's thread that was asked for: the main one, else one whose name begins so or whose id it is"""
    for t in b['threads']:
        if (t['main'] if not wanted else str(t['tid']) == wanted or t['name'].lower().startswith(wanted.lower())):
            if not wanted or t['tid'] in b['s']:
                return t
    return None


def main():
    sys.stdout.reconfigure(errors='replace')
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('log', help='wine.log (-: standard input)')
    p.add_argument('--from', dest='start', type=float, default=0, metavar='SECONDS')
    p.add_argument('--to', dest='end', type=float, default=1e12, metavar='SECONDS')
    p.add_argument('--pid', type=int, help="one program's blocks, when several reported")
    p.add_argument('--thread', help="not the main thread's places: a part of a name, or an id")
    p.add_argument('--elf', help="the build's wineps4 with its symbols")
    p.add_argument('--nm', default='nm')
    p.add_argument('--top', type=int, default=40, help='places to list (40)')
    a = p.parse_args()
    f = sys.stdin if a.log == '-' else open(a.log, encoding='utf8', errors='replace')
    blocks = [b for b in read(f) if a.start <= b['at'] <= a.end and (not a.pid or b['pid'] == a.pid)]
    if not blocks:
        sys.exit('no frame rate report in these seconds of the log (Settings > Diagnostics > Frame rate report)')
    symbols = Symbols(a.elf, a.nm) if a.elf else None
    for pid in dict.fromkeys(b['pid'] for b in blocks):
        show([b for b in blocks if b['pid'] == pid], a, symbols)


def show(blocks, a, symbols):
    print(f"{blocks[0]['program']} (pid {blocks[0]['pid']}): ms a frame, blocks of 10 s")
    print('                                     main thread           its CPU time, %                  the busiest others: CPU (ready)')
    print('   at s   fps   ms longest   GPU    cpu ready  wait   game dxvk wine unix kern   faults')
    for b in blocks:
        t = next((t for t in b['threads'] if t['main']), None)
        s = b['s'].get(t['tid'], (0, {}))[1] if t else {}
        others = ', '.join(f"{o['name']} {o['cpu']:.1f}" + (f" ({o['ready']:.1f})" if o['ready'] >= 0.5 else '') for o in b['threads'] if not o['main'])
        print(f"{b['at']:7.0f} {b['fps']:5.1f} {b['ms']:5.1f} {b['longest']:5d} " + (f"{b['gpu']:6.1f}" if b['gpu'] is not None else '     -') +
              (f"  {t['cpu']:5.1f} {t['ready']:5.1f} {t['wait']:5.1f} " if t else '      -     -     - ') +
              ''.join(f' {s[k]:4.0f}' if k in s else '    -' for k in ('game', 'dxvk', 'wine', 'unix', 'kernel')) + f" {b['faults']:8.1f}   {others}")

    # the thread asked for, over the blocks: each weighs as many frames as it had
    seen = [(b, t) for b in blocks for t in [pick(b, a.thread)] if t and b['frames'] >= 5]
    frames = sum(b['frames'] for b, t in seen)
    if not frames:
        return
    mean = lambda f: sum(f(b, t) * b['frames'] for b, t in seen) / frames
    ms = mean(lambda b, t: b['ms'])
    print(f"\n{seen[0][1]['name']}{', the main thread' if seen[0][1]['main'] else ''}, over {len(seen)} blocks, {frames} frames of {ms:.1f} ms "
          f"({1000 / ms:.1f} a second): CPU {mean(lambda b, t: t['cpu']):.2f}, ready with no core {mean(lambda b, t: t['ready']):.2f}, "
          f"waiting {mean(lambda b, t: t['wait']):.2f} ms a frame")
    waits, kinds, places, parts = {}, {}, {}, {}
    by_number = {b['number']: (b, t) for b, t in seen}
    minutes = {}  # a block with the minute's lines: the blocks they are of
    for b, t in seen:
        six = [by_number[n] for n in range(b['number'] - 5, b['number'] + 1) if n in by_number]
        if b['m'].get(t['tid']) and len(six) == 6:
            minutes[b['number']] = six
    told = {o['number'] for six in minutes.values() for o, _ in six}
    parts_of = 0
    for n, six in minutes.items():
        b, t = by_number[n]
        cpu = sum(ot['cpu'] * o['frames'] for o, ot in six)  # its CPU ms in the six blocks
        parts_of += sum(o['frames'] for o, _ in six)
        for k, v in b['m'][t['tid']]:
            places.setdefault(k, [0, 0])[0] += v / 100 * cpu
        for k, v in b['r'].get(t['tid'], []):
            parts[k] = parts.get(k, 0) + v / 100 * cpu
    for b, t in seen:
        for k, v in t['waits']:
            waits[k] = waits.get(k, 0) + (v[0] if v else 0) * b['frames']
        for k, v in b['x'].get(t['tid'], (0, 0, []))[2]:
            if len(v) == 2:
                c = kinds.setdefault(k, [0, 0])
                c[0] += v[0] * b['frames']
                c[1] += v[1] * b['frames']
        for k, v in b['c'].get(t['tid'], []):
            c = places.setdefault(k, [0, 0])
            c[0] += v / 100 * t['cpu'] * b['frames'] if b['number'] not in told else 0
            c[1] += 1
    if waits:
        print('  slept in: ' + ', '.join(f'{k} {v / frames:.2f}' for k, v in sorted(waits.items(), key=lambda i: -i[1])))
    samples = sum(b['s'].get(t['tid'], (0, {}))[0] for b, t in seen)
    shares = {}
    for b, t in seen:
        for k, v in b['s'].get(t['tid'], (0, {}))[1].items():
            shares[k] = shares.get(k, 0) + v / 100 * t['cpu'] * b['frames']
    print('  CPU ms a frame in: ' + ', '.join(f'{k} {v / frames:.2f}' for k, v in shares.items()))
    if kinds:
        print('\n  its crossings into the Unix side (waits included):  a frame      ms')
        for k, (n, t) in sorted(kinds.items(), key=lambda i: -i[1][1])[:20]:
            print(f'    {label(k, symbols)[:60]:60s} {n / frames:8.1f} {t / frames:7.2f}')
    if parts:
        print('\n  the program\'s own code by the megabyte it is in (hex), ms a frame:')
        listed = sorted(parts.items(), key=lambda i: -i[1])
        for i in range(0, min(len(listed), 40), 8):
            print('    ' + '  '.join(f'{k + "00000":>8s} {v / parts_of:.2f}' for k, v in listed[i:i + 8]))
    print(f'\n  its places ({samples} samples; one is {mean(lambda b, t: t["cpu"]) / samples if samples else 0:.4f} ms a frame):    ms a frame   in blocks\' 25')
    named = {}
    for k, (t, n) in places.items():
        c = named.setdefault(label(k, symbols), [0, 0])
        c[0] += t
        c[1] = max(c[1], n)
    listed = sorted(named.items(), key=lambda i: -i[1][0])[:a.top]
    for k, (t, n) in listed:
        print(f'    {k[:70]:70s} {t / frames:7.2f} {n:6d}')
    print(f"    {'(together)':70s} {sum(v[0] for k, v in listed) / frames:7.2f}\n")


if __name__ == '__main__':
    main()
