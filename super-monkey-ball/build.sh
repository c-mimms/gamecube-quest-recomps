#!/bin/zsh
# Recompile Super Monkey Ball (main.dol) and build the macOS binary build/monkey-ball.
set -e
cd "$(dirname "$0")"
mkdir -p build
obj=build/obj
out=build/monkey-ball
python3 tools/recomp.py disc/sys/main.dol build/gen config/hle.txt | tee build/recomp.log
python3 tools/recomp_rel.py disc/sys/main.dol disc/files/test build/gen | tee -a build/recomp.log
python3 tools/font.py build/gen/font.h
mkdir -p $obj
export obj
print -l build/gen/*.c | xargs -P 14 -n 1 sh -c 'o=$obj/$(basename "$1" .c).o; if ! cmp -s "$1" "$o.src"; then clang -O2 -w -fno-strict-aliasing -ffp-contract=off -Iruntime -Ibuild/gen -c "$1" -o "$o" && cp "$1" "$o.src"; fi' _
clang -O2 -g -Wall -fno-strict-aliasing -ffp-contract=off -Iruntime -Ibuild/gen runtime/*.c mac/*.c $obj/*.o -o $out -I/opt/homebrew/include -L/opt/homebrew/lib -lSDL3 -framework OpenGL -DGL_SILENCE_DEPRECATION -Wl,-stack_size,0x4000000
