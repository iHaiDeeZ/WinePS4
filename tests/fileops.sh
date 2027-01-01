#!/usr/bin/env bash
# fileops.sh: tests/fileops.cpp on Linux with the records the PS4's file system leaves of deleted files (v01.66).
set -eu
HERE="$(cd "$(dirname "$0")" && pwd)"; T="$(mktemp -d)"; r=0
gcc -O1 -Wall -c -o "$T/dead.o" "$HERE/deadentries-preload.c"
g++ -std=c++20 -O1 -Wall -o "$T/fileops" "$HERE/fileops.cpp" "$HERE/../shell/fileops.cpp" "$T/dead.o" -ldl -lpthread
DEAD_ENTRIES_IN=/deadtest DEAD_ENTRIES_LOG="$T/log" timeout 60 "$T/fileops" "$T" || r=$?
rm -rf "$T"; exit $r
