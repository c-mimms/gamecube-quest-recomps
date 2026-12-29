#!/bin/zsh
# Build the recompiled shooter and its Mac test harness.
# "./build.sh watch" makes build/nightfire-watch, a slower build that supports NF_WATCH_WRITE.
set -e
cd "$(dirname "$0")"
obj=build/obj; obj_drv=build/obj-drv; out=build/nightfire; extra=()
if [[ $1 == watch ]]; then obj=build/obj-watch; obj_drv=build/obj-drv-watch; out=build/nightfire-watch; extra=(-DWATCH_WRITES); fi
mkdir -p build
python3 tools/recomp.py disc/files/Nightfire.elf build/gen config/hle.txt | tee build/recomp.log
python3 tools/recomp.py disc/files/driving.elf build/gen-drv config/hle_driving.txt drv_ | tee build/recomp-drv.log
python3 tools/font.py build/gen/font.h
mkdir -p $obj $obj_drv
export obj obj_drv extra
print -l build/gen/*.c | xargs -P 14 -n 1 sh -c 'o=$obj/$(basename "$1" .c).o; if ! cmp -s "$1" "$o.src"; then clang -O2 -w -fno-strict-aliasing -ffp-contract=off '"$extra"' -Iruntime -Ibuild/gen -c "$1" -o "$o" && cp "$1" "$o.src"; fi' _
print -l build/gen-drv/*.c | xargs -P 14 -n 1 sh -c 'o=$obj_drv/$(basename "$1" .c).o; if ! cmp -s "$1" "$o.src"; then clang -O2 -w -fno-strict-aliasing -ffp-contract=off '"$extra"' -Iruntime -Ibuild/gen-drv -c "$1" -o "$o" && cp "$1" "$o.src"; fi' _
clang -O2 -g -Wall -fno-strict-aliasing -ffp-contract=off $extra -Iruntime -Ibuild/gen -Ibuild/gen-drv runtime/*.c mac/*.c $obj/*.o $obj_drv/*.o -o $out -I/opt/homebrew/include -L/opt/homebrew/lib -lSDL3 -framework OpenGL -DGL_SILENCE_DEPRECATION -Wl,-stack_size,0x4000000
