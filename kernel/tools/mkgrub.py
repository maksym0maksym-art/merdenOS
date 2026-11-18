#!/usr/bin/env python3
"""
Готує образи GRUB, які інсталятор MerdenOS записує на диск (system/setup/installer.c).

Результат (у --out, зазвичай build/grub):
  grub_bios_boot.bin    440 Б boot-коду для MBR  (boot.img з GRUB)
  grub_bios_core.bin    core.img з уже прописаним blocklist; на диск лягає з LBA 1
  grub_efi.bin          BOOTX64.EFI (GRUB x86_64-efi) — необов'язково
  grub_installed.cfg    grub.cfg встановленої системи

Усе, що нема чим зібрати (немає grub-mkimage або каталогу платформи), стає ПОРОЖНІМ файлом і
дає попередження: ядро збереться, але інсталятор чесно скаже, що ця збірка без GRUB.

Потрібно (Debian/Ubuntu):  grub-pc-bin  grub-efi-amd64-bin  (разом із grub-common)
                (Fedora):  grub2-tools-extra  grub2-pc-modules  grub2-efi-x64-modules

Чому патчимо тут, а не в ядрі: це те саме, що робить `grub-bios-setup` для встановлення в
проміжок після MBR. Розкладка у нас фіксована (core.img завжди з LBA 1), тож патч — константа,
і її зручно перевіряти/виправляти тут, а не у freestanding-коді.
"""
import argparse, os, shutil, struct, subprocess, sys, tempfile

SECT = 512
CORE_LBA = 1                       # core.img лежить з LBA 1 (розділ починається з LBA 2048)
GAP_SECTORS = 2048 - CORE_LBA     # скільки секторів до початку розділу

# Офсети з grub-core/boot/i386/pc (include/grub/i386/pc/boot.h)
BOOT_KERNEL_SECTOR = 0x5C          # u64: LBA першого сектора core.img (у boot.img)
BLOCKLIST_OFF = SECT - 12          # в останніх 12 байтах першого сектора core.img (diskboot.img)
KERNEL_SEG_PLUS_SECTOR = 0x800 + (SECT >> 4)   # сегмент, куди вантажиться решта core.img

BIOS_MODULES = ["biosdisk", "part_msdos", "fat", "multiboot2", "normal", "configfile", "all_video"]
EFI_MODULES  = ["part_msdos", "part_gpt", "fat", "multiboot2", "normal", "configfile", "all_video"]
BIOS_PREFIX  = "(,msdos1)/boot/grub"   # порожнє ім'я пристрою = той, з якого завантажились (BIOS-диск)
EFI_PREFIX   = "/boot/grub"            # без пристрою = розділ, з якого завантажився BOOTX64.EFI


class GrubError(Exception):
    pass


def patch_bios(boot_img: bytes, core_img: bytes):
    """Повертає (boot_code[440], core_patched). Кидає GrubError, якщо образи не такі, як очікується."""
    if len(boot_img) != SECT or boot_img[510:512] != b"\x55\xAA":
        raise GrubError("boot.img: розмір не 512 або нема підпису 55AA")
    ks = struct.unpack_from("<Q", boot_img, BOOT_KERNEL_SECTOR)[0]
    if ks != 1:
        raise GrubError(f"boot.img: у +0x5C очікувалось стокове kernel_sector=1, знайдено {ks}; "
                        "офсети цієї версії GRUB інші — звірте з include/grub/i386/pc/boot.h")
    nsec = (len(core_img) + SECT - 1) // SECT
    if nsec < 2:
        raise GrubError("core.img закороткий")
    if nsec > GAP_SECTORS:
        raise GrubError(f"core.img займає {nsec} секторів — не влізе в проміжок {GAP_SECTORS}")
    # blocklist у diskboot.img: grub-mkimage сам його заповнює (start=2, len=решта, seg=0x820) або лишає
    # нулі/len=0. Приймаємо лише ці варіанти — усе інше означає, що розкладка не та, яку ми припускаємо.
    start, ln, seg = struct.unpack_from("<QHH", core_img, BLOCKLIST_OFF)
    ok_empty = (start, ln, seg) == (0, 0, 0)
    ok_filled = start == CORE_LBA + 1 and seg == KERNEL_SEG_PLUS_SECTOR and ln in (0, nsec - 1)
    if not (ok_empty or ok_filled):
        raise GrubError(f"core.img: blocklist у кінці першого сектора (start={start}, len={ln}, seg={seg:#x}) "
                        f"не збігається з очікуваним (start={CORE_LBA + 1}, len={nsec - 1}, seg=0x820)")

    boot = bytearray(boot_img)
    struct.pack_into("<Q", boot, BOOT_KERNEL_SECTOR, CORE_LBA)
    core = bytearray(core_img)
    # решта core.img (сектори 2..nsec, рахуючи з 1) — одним суцільним шматком
    struct.pack_into("<QHH", core, BLOCKLIST_OFF, CORE_LBA + 1, nsec - 1, KERNEL_SEG_PLUS_SECTOR)
    return bytes(boot[:440]), bytes(core)


def find_tool(names):
    for n in names:
        p = shutil.which(n)
        if p:
            return p
    return None


def find_dir(env, candidates):
    if os.environ.get(env):
        return os.environ[env]
    for c in candidates:
        if os.path.isdir(c):
            return c
    return None


def run(cmd):
    r = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    if r.returncode:
        raise GrubError(f"{' '.join(cmd)}\n{r.stdout}")


def build_bios(mkimage, pc_dir, out):
    with tempfile.TemporaryDirectory() as t:
        core = os.path.join(t, "core.img")
        run([mkimage, "-O", "i386-pc", "-d", pc_dir, "-p", BIOS_PREFIX, "-o", core] + BIOS_MODULES)
        boot_img = open(os.path.join(pc_dir, "boot.img"), "rb").read()
        boot, core_p = patch_bios(boot_img, open(core, "rb").read())
    open(os.path.join(out, "grub_bios_boot.bin"), "wb").write(boot)
    open(os.path.join(out, "grub_bios_core.bin"), "wb").write(core_p)
    return len(core_p)


def build_efi(mkimage, efi_dir, out):
    dst = os.path.join(out, "grub_efi.bin")
    run([mkimage, "-O", "x86_64-efi", "-d", efi_dir, "-p", EFI_PREFIX, "-o", dst] + EFI_MODULES)
    return os.path.getsize(dst)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--out", default="build/grub")
    ap.add_argument("--cfg", default="configs/grub-installed.cfg")
    ap.add_argument("--mkimage")
    ap.add_argument("--pc-dir")
    ap.add_argument("--efi-dir")
    ap.add_argument("--require-efi", action="store_true",
                    help="помилка, якщо UEFI-образ не зібрано (інакше збірка тихо вийде лише з BIOS)")
    ap.add_argument("--selftest", action="store_true")
    a = ap.parse_args()
    if a.selftest:
        return selftest()

    os.makedirs(a.out, exist_ok=True)
    shutil.copyfile(a.cfg, os.path.join(a.out, "grub_installed.cfg"))
    # Заглушки на випадок, коли частину зібрати нема чим: рівно 1 байт, бо objcopy не бере порожній файл.
    # Ядро (setup.c) вважає образ відсутнім, якщо його розмір <= 1.
    for n in ("grub_bios_boot.bin", "grub_bios_core.bin", "grub_efi.bin"):
        open(os.path.join(a.out, n), "wb").write(b"\0")

    mk = a.mkimage or find_tool(["grub-mkimage", "grub2-mkimage"])
    pc = a.pc_dir or find_dir("GRUB_PC_DIR", ["/usr/lib/grub/i386-pc", "/usr/lib/grub2/i386-pc"])
    ef = a.efi_dir or find_dir("GRUB_EFI_DIR", ["/usr/lib/grub/x86_64-efi", "/usr/lib/grub2/x86_64-efi"])
    status = {}
    if not mk:
        print("mkgrub: WARNING: grub-mkimage не знайдено — інсталятор буде без завантажувача", file=sys.stderr)
    else:
        for what, d, fn in (("BIOS", pc, build_bios), ("UEFI", ef, build_efi)):
            if not d:
                print(f"mkgrub: WARNING: нема каталогу GRUB для {what} (задайте GRUB_{'PC' if what == 'BIOS' else 'EFI'}_DIR або встановіть "
                      f"{'grub-pc-bin' if what == 'BIOS' else 'grub-efi-amd64-bin'}) — цю частину пропускаю", file=sys.stderr)
                continue
            try:
                status[what] = fn(mk, d, a.out)
            except GrubError as e:
                print(f"mkgrub: ERROR ({what}): {e}", file=sys.stderr)
                return 1
    if a.require_efi and "UEFI" not in status:
        print("mkgrub: ERROR: UEFI-образ обов'язковий, але не зібраний.\n"
              "        Встановіть:  sudo apt install grub-efi-amd64-bin\n"
              "        (для UEFI-завантаження самого ISO також: xorriso mtools)", file=sys.stderr)
        return 1
    print("mkgrub: " + (", ".join(f"{k}: {v} B" for k, v in status.items()) or "заглушки"))
    return 0


def selftest():
    boot = bytearray(SECT); boot[0] = 0xEB; boot[510:512] = b"\x55\xAA"
    struct.pack_into("<Q", boot, BOOT_KERNEL_SECTOR, 1)
    for tail in (b"\0" * 12, struct.pack("<QHH", 2, 0, 0x820), struct.pack("<QHH", 2, 37, 0x820)):
        core = bytearray(os.urandom(SECT * 37 + 100)); core[BLOCKLIST_OFF:SECT] = tail
        b, c = patch_bios(bytes(boot), bytes(core))
        assert len(b) == 440 and b == bytes(boot[:440])
        assert struct.unpack_from("<QHH", c, BLOCKLIST_OFF) == (2, 37, 0x820), "blocklist: 38 секторів = 1 + 37"
        assert c[:BLOCKLIST_OFF] == bytes(core[:BLOCKLIST_OFF]) and c[SECT:] == bytes(core[SECT:])
    def bad(fn, what):
        try: fn()
        except GrubError: return
        raise AssertionError(what)
    bad(lambda: patch_bios(bytes(boot[:100]), bytes(SECT * 5)), "короткий boot.img")
    b2 = bytearray(boot); struct.pack_into("<Q", b2, BOOT_KERNEL_SECTOR, 7)
    bad(lambda: patch_bios(bytes(b2), bytes(SECT * 5)), "нестокове kernel_sector")
    c2 = bytearray(SECT * 5); c2[BLOCKLIST_OFF:SECT] = b"\x01" * 12
    bad(lambda: patch_bios(bytes(boot), bytes(c2)), "сторонній blocklist")
    c3 = bytearray(SECT * 5); c3[BLOCKLIST_OFF:SECT] = struct.pack("<QHH", 2, 99, 0x820)
    bad(lambda: patch_bios(bytes(boot), bytes(c3)), "len не збігається з розміром образу")
    bad(lambda: patch_bios(bytes(boot), bytes(SECT * (GAP_SECTORS + 1))), "завеликий core.img")
    print("mkgrub selftest: OK")
    return 0


if __name__ == "__main__":
    sys.exit(main())
