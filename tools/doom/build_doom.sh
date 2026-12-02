#!/bin/sh
# Збирає doomgeneric як статичний 32-бітний ELF для MerdenOS. Запускати на Linux/WSL з gcc-multilib:
#     sudo apt install gcc-multilib git
#     ./tools/doom/build_doom.sh
# Результат: extra/doom. Далі покладіть туди ж doom1.wad (shareware, вільно поширюється) і зберіть ISO.
set -e
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
WORK="/tmp/merden-doom"
mkdir -p "$WORK" "$ROOT/extra"
[ -d "$WORK/doomgeneric" ] || git clone --depth 1 https://github.com/ozkl/doomgeneric "$WORK/doomgeneric"
cd "$WORK/doomgeneric/doomgeneric"
cp "$ROOT/tools/doom/doomgeneric_merden.c" .

# усі файли рушія, крім чужих платформ і звукових бекендів (SDL/Allegro)
SRC=$(ls *.c | grep -v -E '^doomgeneric_(xlib|sdl|allegro|emscripten|soso|sosox|linuxvt|win)\.c$' \
             | grep -v -E '^i_(sdl|allegro)(sound|music)\.c$')

gcc -m32 -static -no-pie -fno-pie -O2 -w -fno-stack-protector \
    -DNORMALUNIX -DLINUX -D_DEFAULT_SOURCE \
    $SRC -o "$ROOT/extra/doom" -lm

echo "OK: $ROOT/extra/doom"
file "$ROOT/extra/doom" || true
echo "Тепер: покладіть doom1.wad у $ROOT/extra/ і зберіть ISO (make); у MerdenOS: exec doom"
