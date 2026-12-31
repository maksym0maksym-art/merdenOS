.DEFAULT_GOAL := all
EFI_CC = gcc
EFI_CRFLAGS = -I /usr/include/efi -I /usr/include/efi/x86_64 -fPIC -fshort-wchar -mno-red-zone -Wall -Wextra -Werror -Wno-unused-parameter -Wno-missing-field-initializers
LIBGCC := $(shell gcc -m32 -print-libgcc-file-name) 

CFLAGS = -m32 -ffreestanding -fno-pie -fno-pic -g -O0 -fno-stack-protector -fexec-charset=CP1251 -DFS_NAMES_CP1251
LDFLAGS = -m elf_i386 -nostdlib -T kernel/linker/linker.ld

FAST_CFLAGS   = $(CFLAGS) -O2 -mno-sse -mno-sse2 -mno-mmx
# Для модулів, що раніше йшли з -O0: той самий -O2, але без агресивних припущень про alias/NULL,
# щоб код, написаний "під -O0", поводився так само. Драйвери з MMIO/DMA мають volatile та бар'єри.
OPT_CFLAGS    = $(FAST_CFLAGS) -fno-strict-aliasing -fno-delete-null-pointer-checks -fwrapv
GUI_CFLAGS    = $(CFLAGS) -DGUI_BUILD
SERIAL_CFLAGS = $(CFLAGS) -DSERIAL_BUILD

# Образи GRUB для інсталятора (див. kernel/tools/mkgrub.py). Без grub-mkimage збірка працює, але
# інсталятор скаже "no GRUB in this build".
# UEFI-образ обов'язковий; збірку лише з BIOS можна дозволити: make GRUB_REQUIRE_EFI=0
grub-blobs:
	mkdir -p build/obj build/grub
	python3 kernel/tools/mkgrub.py --out build/grub --cfg configs/grub-installed.cfg $(if $(filter 0,$(GRUB_REQUIRE_EFI)),,--require-efi)
	cd build/grub && for f in grub_bios_boot.bin grub_bios_core.bin grub_efi.bin grub_installed.cfg; do \
		objcopy -I binary -O elf32-i386 -B i386 $$f ../obj/$$(echo $$f | tr . _).o || exit 1; done

# Шпалери тем: PNG з kernel/images/wp вбудовуються в ядро як сирі дані (як grub-blobs).
# Символи _binary_<імʼя>_png_start / _end використовує system/GUI/theme.c.
wallpapers:
	mkdir -p build/obj
	cd kernel/images/wp && for f in *.png; do \
		objcopy -I binary -O elf32-i386 -B i386 $$f ../../../build/obj/wp_$$(echo $$f | tr . _).o || exit 1; done

all: grub-blobs wallpapers
	mkdir -p build/obj build/bin build/iso/boot/grub build/iso/EFI/BOOT

	gcc $(OPT_CFLAGS) -c kernel/kernel.c -o build/obj/kernel.o
	gcc $(CFLAGS) -c kernel/drivers/vga.c -o build/obj/vga.o
	gcc $(OPT_CFLAGS) -c kernel/drivers/keyboard.c -o build/obj/keyboard.o
	gcc $(CFLAGS) -c kernel/errors/kernel-panic.c -o build/obj/kp.o
	gcc $(CFLAGS) -c kernel/drivers/gpu/intel_gpu.c -o build/obj/gpu.o
	gcc $(CFLAGS) -c kernel/drivers/gpu/BGA.c -o build/obj/bga.o
	gcc $(CFLAGS) -c kernel/drivers/net/wifi.c -o build/obj/wifi.o
	gcc $(OPT_CFLAGS) -c kernel/drivers/net/wifi_crypto.c -o build/obj/wifi_crypto.o
	gcc $(OPT_CFLAGS) -c stdlib/stdio.c -o build/obj/stdio.o
	gcc $(CFLAGS) -c kernel/GDT/GDT.c -o build/obj/GDT.o
	gcc $(CFLAGS) -c kernel/IDT/IDT.c -o build/obj/IDT.o
	gcc $(CFLAGS) -c kernel/system.c -o build/obj/system.o
	gcc $(CFLAGS) -c kernel/drivers/mouse/usb_net.c -o build/obj/usb_net.o
	gcc $(CFLAGS) -c kernel/PIC/PIC.c -o build/obj/PIC.o
	gcc $(OPT_CFLAGS) -c system/shell/shell.c -o build/obj/shell.o
	gcc $(OPT_CFLAGS) -c system/setup/merden_cfg.c -o build/obj/merden_cfg.o 
	gcc $(FAST_CFLAGS) -c kernel/drivers/frambuffer.c -o build/obj/framebuffer.o
	gcc $(FAST_CFLAGS) -c kernel/fonts/font.c -o build/obj/font.o
	gcc $(OPT_CFLAGS) -c kernel/drivers/net/netdev.c -o build/obj/netdev.o 
	gcc $(OPT_CFLAGS) -c kernel/drivers/net/NET.c -o build/obj/NET.o
	gcc $(OPT_CFLAGS) -c kernel/drivers/net/iwl.c -o build/obj/iwl.o
	gcc $(OPT_CFLAGS) -c kernel/drivers/net/net_udp.c -o build/obj/net_udp.o
	gcc $(OPT_CFLAGS) -x c -c kernel/drivers/net/NET_cmd.c -o build/obj/net_cmd.o
	gcc $(OPT_CFLAGS) -c kernel/drivers/net/E1000.c -o build/obj/E1000.o
	g++ -m32 -ffreestanding -fno-exceptions -fno-rtti -fno-pie -fno-pic -fno-stack-protector -fno-threadsafe-statics -nostdlib -O0 -c kernel/drivers/net/ethernet.cpp -o build/obj/ethernet.o
	gcc $(CFLAGS) -c kernel/fonts/fonts_gen.c -o build/obj/fonts_gen.o
	gcc $(OPT_CFLAGS) -c kernel/drivers/rtc.c -o build/obj/rtc.o
	gcc $(OPT_CFLAGS) -c system/top_panel/top_panel.c -o build/obj/top_panel.o
	gcc $(OPT_CFLAGS) -c kernel/drivers/IDE_drive.c -o build/obj/IDE.o
	gcc $(OPT_CFLAGS) -c kernel/filesystems/ram_files.c -o build/obj/ram_files.o
	gcc $(OPT_CFLAGS) -c kernel/drivers/bmp.c -o build/obj/bmp.o
	gcc $(CFLAGS) -c kernel/drivers/mouse/PCI.c -o build/obj/pci.o
	gcc $(OPT_CFLAGS) -c kernel/drivers/mouse/UHCI.c -o build/obj/uhci.o
	gcc $(OPT_CFLAGS) -c kernel/drivers/mouse/cursor_clean.c -o build/obj/cursor_clear.o
	gcc $(OPT_CFLAGS) -c kernel/drivers/mouse/USB.c -o build/obj/usb.o
	gcc $(OPT_CFLAGS) -c kernel/drivers/mouse/usb_mem.c -o build/obj/usb_mem.o
	g++ -m32 -ffreestanding -fno-exceptions -fno-rtti -fno-stack-protector -c kernel/drivers/pc_speaker.cpp -o build/obj/speaker.o
	g++ -m32 -ffreestanding -fno-exceptions -fno-rtti -fno-stack-protector -c kernel/drivers/speaker_api.cpp -o build/obj/speaker_api.o
	gcc $(OPT_CFLAGS) -c kernel/drivers/mouse/Hid_Mouse.c -o build/obj/hid_mouse.o
	gcc $(OPT_CFLAGS) -c kernel/drivers/mouse/mouse_cmd.c -o build/obj/mouse_cmd.o
	gcc $(OPT_CFLAGS) -c kernel/drivers/mouse/xhci.c -o build/obj/xhci.o
	gcc $(OPT_CFLAGS) -c kernel/drivers/mouse/xhci_hid.c -o build/obj/xhci_hid.o
	gcc $(OPT_CFLAGS) -c kernel/drivers/mouse/usb_msc.c -o build/obj/usb_msc.o
	gcc $(CFLAGS) -c kernel/drivers/mouse/usb_dbg.c -o build/obj/usb_dbg.o
	gcc $(OPT_CFLAGS) -c kernel/drivers/mouse/usb_libc.c -o build/obj/usb_libc.o
	gcc $(OPT_CFLAGS) -c kernel/filesystems/fat32.c -o build/obj/fat32.o
	gcc $(OPT_CFLAGS) -c kernel/filesystems/EXFAT.c -o build/obj/exfat_fs.o
	gcc $(OPT_CFLAGS) -c system/shell/usbfs.c -o build/obj/usbfs.o
	gcc $(OPT_CFLAGS) -c system/shell/graphic/console.c -o build/obj/console.o
	gcc $(CFLAGS) -c kernel/images/image.c -o build/obj/image.o
	gcc $(CFLAGS) -c kernel/drivers/ACPI.c -o build/obj/acpi.o
	gcc $(CFLAGS) -c kernel/drivers/hardware.c -o build/obj/hardware.o
	gcc $(CFLAGS) -c kernel/boot/debug_power.c -o build/obj/db_p.o
	gcc $(FAST_CFLAGS) -c kernel/drivers/mouse/mouse.c -o build/obj/mouse.o
	gcc $(OPT_CFLAGS) -c kernel/drivers/mouse/i2c_dw.c -o build/obj/i2c_dw.o
	gcc $(OPT_CFLAGS) -c kernel/drivers/mouse/i2c_hid.c -o build/obj/i2c_hid.o
	gcc $(OPT_CFLAGS) -c kernel/drivers/mouse/touchpad.c -o build/obj/touchpad.o
	gcc $(CFLAGS) -c kernel/drivers/mouse/pci_dump.c -o build/obj/pci_dump.o
	gcc $(OPT_CFLAGS) -c kernel/memory/PMM.c -o build/obj/pmm.o
	gcc $(OPT_CFLAGS) -c kernel/drivers/mouse/ps2.c -o build/obj/ps2_mouse.o
	gcc $(OPT_CFLAGS) -c kernel/memory/memory.c -o build/obj/memory.o
	gcc $(OPT_CFLAGS) -c kernel/schluder/schluder.c -o build/obj/schluder.o
	gcc $(CFLAGS) -O2 -c kernel/drivers/png.c -o build/obj/png.o
	gcc $(CFLAGS) -O2 -c kernel/drivers/pndraw.c -o build/obj/pngdraw.o
	gcc $(FAST_CFLAGS) -c system/GUI/imgview.c -o build/obj/imgview.o
	gcc $(CFLAGS) -O2 -c system/GUI/browser/web_core.c -o build/obj/web_core.o
	gcc $(CFLAGS) -O2 -c system/GUI/browser/web_css.c -o build/obj/web_css.o
	gcc $(CFLAGS) -O2 -c system/GUI/browser/web_layout.c -o build/obj/web_layout.o
	gcc $(CFLAGS) -c kernel/usermode/upaging.c -o build/obj/upaging.o
	gcc $(CFLAGS) -c kernel/usermode/uproc.c -o build/obj/uproc.o
	gcc $(CFLAGS) -c kernel/usermode/uembed.c -o build/obj/uembed.o
	gcc $(CFLAGS) -O2 -c system/GUI/browser/web_js.c -o build/obj/web_js.o
	gcc $(CFLAGS) -O2 -c system/GUI/browser/web_svg.c -o build/obj/web_svg.o
	gcc $(CFLAGS) -O2 -c system/GUI/browser/browser_pages.c -o build/obj/browser_pages.o
	gcc $(OPT_CFLAGS) -c kernel/drivers/net/net_tls.c    -o build/obj/net_tls.o
	gcc $(CFLAGS) -c kernel/usermode/usermode.c -o build/obj/usermode.o
	gcc $(OPT_CFLAGS) -c kernel/drivers/net/Net_crypto.c -o build/obj/net_crypto.o
	gcc $(OPT_CFLAGS) -c system/GUI/browser/browser.c -o build/obj/browser.o
	nasm -f elf32 kernel/schluder/switch.asm -o build/obj/switch.elf
	gcc $(OPT_CFLAGS) -x c -c kernel/drivers/net/net_tcp.c  -o build/obj/net_tcp.o
	gcc $(OPT_CFLAGS) -x c -c kernel/drivers/net/net_http.c -o build/obj/net_http.o
	gcc $(FAST_CFLAGS) -c system/GUI/calc.c -o build/obj/calc.o 
	gcc $(OPT_CFLAGS) -c langs/MerdenLanguage/merden.c -o build/obj/merden.o
	gcc $(OPT_CFLAGS) -c langs/Python/mpy.c -o build/obj/mpy.o
	gcc $(OPT_CFLAGS) -c kernel/drivers/klog.c -o build/obj/klog.o
	nasm -f elf32 kernel/boot/boot.asm -o build/obj/boot.elf
	nasm -f elf32 kernel/IDT/IDT.asm -o build/obj/IDT_ASM.elf
	nasm -f elf32 kernel/GDT/GDT_realmode.asm -o build/obj/gd_rm.elf
	nasm -f elf32 kernel/GDT/GDT.asm -o build/obj/gd_pm.elf
	nasm -f elf32 kernel/drivers/mouse/idt_flush.asm 
	python3 kernel/tools/bmp2c.py kernel/tools/wallpaper.png kernel/images/wallpaper.c wallpaper
	gcc $(CFLAGS) -c kernel/images/wallpaper.c -o build/obj/wallpaper.o
	gcc $(FAST_CFLAGS) -c system/GUI/gui.c -o build/obj/gui.o
	gcc $(OPT_CFLAGS) -c system/GUI/demo/gui_demo.c -o build/obj/gui_demo.o
	gcc $(OPT_CFLAGS) -c system/setup/setup.c -o build/obj/setup.o
	gcc $(OPT_CFLAGS) -c system/setup/installer.c -o build/obj/installer.o
	gcc $(OPT_CFLAGS) -c kernel/filesystems/fat32_mkfs.c -o build/obj/fat32_mkfs.o
	gcc $(OPT_CFLAGS) -c kernel/memory/bootmod.c -o build/obj/bootmod.o
	gcc $(FAST_CFLAGS) -c system/GUI/terminal.c -o build/obj/terminal.o
	gcc $(FAST_CFLAGS) -c system/GUI/theme.c -o build/obj/theme.o
	gcc $(FAST_CFLAGS) -c system/GUI/settings.c -o build/obj/settings.o
	gcc $(CFLAGS) -O2 -c system/GUI/editor.c -o build/obj/editor.o
	gcc $(FAST_CFLAGS) -c system/GUI/pain.c  -o build/obj/paint.o
	gcc $(FAST_CFLAGS) -c system/GUI/explorer.c  -o build/obj/explorer.o
	gcc $(FAST_CFLAGS) -c system/GUI/syntax_c.c -o build/obj/syntax_c.o
	python3 kernel/tools/bmp2c.py kernel/tools/doge_1090x818.bmp kernel/images/image.c doge

	ld $(LDFLAGS) \
		build/obj/merden.o \
		build/obj/mpy.o \
		build/obj/xhci.o \
		build/obj/xhci_hid.o \
		build/obj/ethernet.o \
		build/obj/E1000.o \
		build/obj/NET.o \
		build/obj/web_svg.o \
		build/obj/netdev.o \
		build/obj/usb_msc.o \
		build/obj/usb_dbg.o \
		build/obj/usermode.o \
		build/obj/net_tls.o \
		 build/obj/net_crypto.o \
		build/obj/usb_libc.o \
		build/obj/usb_net.o \
		build/obj/net_udp.o \
		build/obj/fat32.o \
		build/obj/exfat_fs.o \
		build/obj/pmm.o \
		build/obj/memory.o \
		build/obj/gpu.o \
		build/obj/bga.o \
		build/obj/wifi.o \
		build/obj/upaging.o \
		build/obj/uproc.o \
		build/obj/uembed.o \
		build/obj/wifi_crypto.o \
		build/obj/schluder.o \
		build/obj/net_tcp.o \
		build/obj/net_http.o \
		build/obj/png.o \
		build/obj/pngdraw.o \
		build/obj/net_cmd.o \
		build/obj/imgview.o \
		build/obj/web_core.o \
		build/obj/speaker_api.o \
		build/obj/speaker.o \
		build/obj/web_css.o \
		build/obj/web_layout.o \
		build/obj/web_js.o \
		build/obj/browser_pages.o \
		build/obj/browser.o \
		build/obj/switch.elf \
		build/obj/explorer.o \
		build/obj/usbfs.o \
		build/obj/syntax_c.o \
		build/obj/klog.o \
		build/obj/boot.elf \
		build/obj/mouse_cmd.o \
		build/obj/calc.o \
		build/obj/paint.o \
		build/obj/acpi.o \
		build/obj/console.o \
		build/obj/iwl.o \
		build/obj/editor.o \
		build/obj/wallpaper.o \
		build/obj/pci_dump.o \
		build/obj/gui_demo.o \
		build/obj/setup.o \
		build/obj/installer.o \
		build/obj/fat32_mkfs.o \
		build/obj/bootmod.o \
		build/obj/grub_bios_boot_bin.o \
		build/obj/grub_bios_core_bin.o \
		build/obj/grub_efi_bin.o \
		build/obj/grub_installed_cfg.o \
		build/obj/gui.o \
		build/obj/merden_cfg.o \
		build/obj/terminal.o \
		build/obj/theme.o \
		build/obj/settings.o \
		build/obj/wp_*.o \
		build/obj/mouse.o \
		build/obj/cursor_clear.o \
		build/obj/i2c_dw.o \
		build/obj/i2c_hid.o \
		build/obj/touchpad.o \
		build/obj/ps2_mouse.o \
		build/obj/db_p.o \
		build/obj/hid_mouse.o \
		build/obj/usb_mem.o \
		build/obj/usb.o \
		build/obj/uhci.o \
		build/obj/pci.o \
		build/obj/ram_files.o \
		build/obj/bmp.o \
		build/obj/hardware.o \
        build/obj/image.o \
		build/obj/top_panel.o \
		build/obj/rtc.o \
		build/obj/framebuffer.o \
		build/obj/font.o \
		build/obj/fonts_gen.o \
		build/obj/kernel.o \
		build/obj/vga.o \
		build/obj/keyboard.o \
		build/obj/kp.o \
		build/obj/system.o \
		build/obj/stdio.o \
		build/obj/GDT.o \
		build/obj/IDT.o \
		build/obj/IDT_ASM.elf \
		build/obj/gd_rm.elf \
		build/obj/gd_pm.elf \
		build/obj/PIC.o \
		build/obj/shell.o \
		build/obj/IDE.o \
		$(LIBGCC) \
		-o build/bin/kernel.bin

	cp build/bin/kernel.bin build/iso/boot/kernel.bin

	echo 'set timeout=0' > build/iso/boot/grub/grub.cfg
	echo 'insmod all_video' >> build/iso/boot/grub/grub.cfg
	echo 'set gfxmode=1920x1080x32,1600x900x32,1366x768x32,1280x720x32,1024x768x32,auto' >> build/iso/boot/grub/grub.cfg
	echo 'set gfxpayload=1920x1080x32,1600x900x32,1366x768x32,1280x720x32,1024x768x32,auto' >> build/iso/boot/grub/grub.cfg
	echo 'menuentry "MerdenOS" {' >> build/iso/boot/grub/grub.cfg
	echo '    multiboot2 /boot/kernel.bin' >> build/iso/boot/grub/grub.cfg
	echo '    module2 /boot/kernel.bin kernel.bin' >> build/iso/boot/grub/grub.cfg
	for f in extra/*; do if [ -f "$$f" ]; then cp "$$f" build/iso/boot/; echo "    module2 /boot/$$(basename $$f) $$(basename $$f)" >> build/iso/boot/grub/grub.cfg; fi; done
	echo '    boot' >> build/iso/boot/grub/grub.cfg
	echo '}' >> build/iso/boot/grub/grub.cfg
	grub-mkrescue -o build/MerdenOS.iso build/iso

.PHONY: all grub-blobs clean run

clean:
	rm -rf build

run:
	qemu-system-i386 \
		-machine q35 \
		-m 512M \
		-cdrom build/MerdenOS.iso \
		-boot d

# ============================================================
# TKlibcxx
# ============================================================

TKLIBCXX_DIR := libraries/TKlibcxx

TKLIBCXX_CPPFLAGS := \
    -I$(TKLIBCXX_DIR)/include \
    -I$(TKLIBCXX_DIR) \
    -I$(TKLIBCXX_DIR)/vector/include

TKLIBCXX_CXXFLAGS := \
    -m32 \
    -std=c++20 \
    -ffreestanding \
    -fno-pie \
    -fno-pic \
    -fno-exceptions \
    -fno-rtti \
    -fno-stack-protector \
    -nostdinc++

TKLIBCXX_SOURCES := \
    $(TKLIBCXX_DIR)/memory/src/new/newfns.cpp \
    $(TKLIBCXX_DIR)/string/src/bits/char_traits.cpp

TKLIBCXX_OBJECTS := \
    build/obj/tk_newfns.o \
    build/obj/tk_char_traits.o

TKLIBCXX_LIBRARY := build/lib/libtkstdc++.a