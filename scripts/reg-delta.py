#!/usr/bin/env python3
"""The keys a Wine registry file gained or changed: reg-delta.py <before.reg> <after.reg> [skip...] > delta.reg

Prints the header of <after> and every [key] section of <after> that <before> lacks or has with other
values (the whole section, as <after> has it), but those whose name starts with a <skip> (as written in
the file: System\\ControlSet001 for the PC's devices, which the PC's Wine set up while it ran). Appended to a registry file, wineserver merges each into
the key of that name (server/registry.c: load_key opens a key that is there, values are set over).
WinePS4 adds Wine Mono's support package to the console's prefix this way (scripts/fetch-addons.sh,
port/ps4_main.c add_registry_keys): the keys its MSI writes, without running the MSI there."""
import sys


def sections(path):
    with open(path, encoding="utf-8", errors="surrogateescape") as f:
        text = f.read()
    head, _, rest = text.partition("\n[")
    out = {}
    order = []
    for chunk in ("[" + rest).split("\n["):
        if not chunk.strip():
            continue
        chunk = chunk if chunk.startswith("[") else "[" + chunk
        keyline, _, body = chunk.partition("\n")
        name = keyline[: keyline.rfind("]") + 1]
        # the values without the key's times (a key that was only touched is not a change)
        values = [l for l in body.split("\n") if l.strip() and not l.startswith("#time=")]
        out[name] = (chunk.rstrip("\n"), values)
        order.append(name)
    return head, out, order


def main():
    _, before, _ = sections(sys.argv[1])
    head, after, order = sections(sys.argv[2])
    skip = tuple("[" + s for s in sys.argv[3:])
    sys.stdout.write(head.rstrip("\n") + "\n")
    n = 0
    for name in order:
        chunk, values = after[name]
        if name in before and before[name][1] == values or name.startswith(skip):
            continue
        sys.stdout.write("\n" + chunk + "\n")
        n += 1
    print(f"{n} keys", file=sys.stderr)


if __name__ == "__main__":
    main()
