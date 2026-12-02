#!/bin/sh
# Перезібрати тестові ELF і вбудований масив uembed.c (потрібен gcc з -m32 і python3).
set -e
cd "$(dirname "$0")"
for t in hello fault; do
  gcc -m32 -static -nostdlib -no-pie -fno-pie -ffreestanding -fno-stack-protector -O1 \
      -Wl,-Ttext-segment=0x08048000 -Wl,--build-id=none -o $t.elf $t.c
done
python3 - << 'PY'
out = ["/* Згенеровано з kernel/code/usermode/tests/ (hello.c, fault.c) (див. tests/build.sh). Не редагувати вручну. */",
       "#include <stdint.h>", ""]
for n in ("hello", "fault"):
    b = open(n + ".elf", "rb").read()
    out.append(f"const uint8_t um_{n}_elf[] = {{")
    for i in range(0, len(b), 16):
        out.append("    " + ", ".join(f"0x{x:02x}" for x in b[i:i+16]) + ",")
    out.append("};")
    out.append(f"const uint32_t um_{n}_elf_size = {len(b)};")
    out.append("")
open("../uembed.c", "w").write("\n".join(out))
PY
echo "uembed.c regenerated"
