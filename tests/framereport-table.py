#!/usr/bin/env python3
"""Host test of scripts/frame-report.py on the made-up blocks of tests/framereport.c:  python3 tests/framereport-table.py ./framereport"""
import re
import subprocess
import sys
from pathlib import Path

SCRIPT = Path(__file__).resolve().parent.parent / 'scripts' / 'frame-report.py'
text = subprocess.run([sys.argv[1], 'print'], capture_output=True, text=True, check=True).stdout


def table(log, *options):
    r = subprocess.run([sys.executable, str(SCRIPT), '-', *options], input=log, capture_output=True, text=True)
    return re.sub(' +', ' ', r.stdout), r.returncode


def expect(what, out, *parts):
    for part in parts:
        if part not in out:
            sys.exit(f'FAILED {what}: no "{part}" in\n{out}')
    print('ok  ', what)


main = (' 40.0 25.0 64 10.0 17.5 1.2 6.2 40 20 10 15 10 10.0 Foreground__Work 2.5', 'over 7 blocks, 2800 frames of 25.0 ms (40.0 a second): CPU 17.50, ',
        'slept in: uwait 6.25', 'game 7.00, dxvk 3.50, wine 1.75, unix 2.62, kernel 1.75, other 0.88', 'NtWaitForAlertByThreadId 10.0 3.75',
        ' exe+1a00 5.25 7', ' sys454 (_umtx_op) 1.05 7', '(together) 17.50')
expect('the main thread, a minute and a block', table(text)[0], '000000 7.00', *main)
expect('the same without the minute', table(re.sub(r'.*\.6 [mr] .*\n', '', text))[0], *main)
expect('a part of the time: the blocks\' own places', table(text, '--from', '20', '--to', '45')[0], 'over 3 blocks, 1200 frames', ' exe+1a00 5.25 3')
expect('another thread', table(text, '--thread', 'foreg')[0], 'Foreground__Work, over 7 blocks', 'uwait 11.25, select 11.25', ' exe+5100 0.03 7')
cut = text[:text.index(' c 101: ', len(text) // 2) + 40]
expect('a log cut off in a line, others\' lines between', table(cut.replace('\n', '\n[ 1.00] some other line, frame report\n'))[0], ' exe+1a00 5.25 ')
out, code = table('[ 1.00] nothing here\n')
if out or code != 1:
    sys.exit('FAILED a log without a report')
print('ok   a log without a report')
