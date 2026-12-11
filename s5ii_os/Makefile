CLANG    := clang
LLD      := ld.lld
OBJCOPY  := llvm-objcopy
OBJDUMP  := llvm-objdump
PYTHON   := python3

DG_DIR   := ../doom/generic/doomgeneric
DOOM_DIR := ../doom/s5ii_doom
BUILD    := build

DOOM_SRCS := \
    dummy.c am_map.c doomdef.c doomstat.c dstrings.c d_event.c d_items.c \
    d_iwad.c d_loop.c d_main.c d_mode.c d_net.c f_finale.c f_wipe.c g_game.c \
    hu_lib.c hu_stuff.c info.c i_cdmus.c i_endoom.c i_joystick.c i_scale.c \
    i_system.c i_timer.c memio.c m_argv.c m_bbox.c m_cheat.c \
    m_config.c m_controls.c m_fixed.c m_menu.c m_misc.c m_random.c \
    p_ceilng.c p_doors.c p_enemy.c p_floor.c p_inter.c p_lights.c p_map.c \
    p_maputl.c p_mobj.c p_plats.c p_pspr.c p_saveg.c p_setup.c p_sight.c \
    p_spec.c p_switch.c p_telept.c p_tick.c p_user.c r_bsp.c r_data.c \
    r_draw.c r_main.c r_plane.c r_segs.c r_sky.c r_things.c sha1.c sounds.c \
    statdump.c st_lib.c st_stuff.c s_sound.c tables.c v_video.c wi_stuff.c \
    w_checksum.c w_file.c w_main.c w_wad.c z_zone.c i_input.c i_video.c \
    doomgeneric.c

A64_COMMON_FLAGS := \
    --target=aarch64-none-elf \
    -ffreestanding -nostdlib -nostdinc -fno-builtin -fno-common \
    -mgeneral-regs-only -mstrict-align -mcmodel=small \
    -fno-pie -fno-pic -fno-stack-protector -fno-asynchronous-unwind-tables \
    -Os \
    -DCMAP256 -DDOOMGENERIC_RESX=320 -DDOOMGENERIC_RESY=200 \
    -DS5II_NO_FLOAT -DNORMALUNIX -DLINUX \
    -Iinclude -I$(DG_DIR) -I$(DOOM_DIR) -isystem $(DOOM_DIR)/s5ii_libc/include \
    -Wno-unused-variable -Wno-unused-function -Wno-pointer-sign \
    -Wno-format -Wno-sign-compare -Wno-deprecated-non-prototype

A64_KERN_CFLAGS := $(A64_COMMON_FLAGS) -ffunction-sections -fdata-sections
A64_DOOM_CFLAGS := $(A64_COMMON_FLAGS) -ffunction-sections

HOST_COMMON_FLAGS := \
    -O2 -g -fno-common \
    -DLANTERN_HOST_TEST -DS5II_HOST_TEST \
    -DCMAP256 -DDOOMGENERIC_RESX=320 -DDOOMGENERIC_RESY=200 \
    -DS5II_NO_FLOAT -DNORMALUNIX -DLINUX -D_DEFAULT_SOURCE \
    -Iinclude -I$(DG_DIR) -I$(DOOM_DIR) \
    -Wno-unused-variable -Wno-unused-function -Wno-pointer-sign \
    -Wno-format -Wno-sign-compare -Wno-deprecated-non-prototype

KERN_SRCS := \
    runtime/lantern_libc.c \
    kernel/kern_disp.c \
    kernel/kern_disp_own.c \
    kernel/kern_input.c \
    kernel/kern_broker.c \
    kernel/kern_instruments.c \
    kernel/kern_raw_codec.c \
    kernel/s5raw2_codec.c \
    kernel/kern_raw_rec.c \
    kernel/kern_recipe.c \
    kernel/kern_scan.c \
    kernel/kern_patches.c \
    kernel/kern_modes.c \
    kernel/kern_main.c \
    shell/home_ui.c \
    modules/lantern_scan.c \
    modules/mod_workbench.c \
    modules/mod_inspector.c \
    modules/mod_doom.c \
    modules/mod_settings.c \
    modules/mod_patches.c \
    modules/mod_raw.c \
    modules/mod_dprobe.c \
    modules/mod_sound_preview.c

A64_KERN_OBJS := \
    $(BUILD)/a64/crt0.o \
    $(patsubst %.c,$(BUILD)/a64/%.o,$(notdir $(KERN_SRCS)))

A64_DOOM_ISOLATED_OBJS := \
    $(BUILD)/a64_dg/w_file_lantern.o \
    $(BUILD)/a64_dg/s5ii_sound.o \
    $(patsubst %.c,$(BUILD)/a64_dg/%.o,$(DOOM_SRCS))

HOST_KERN_OBJS := \
    $(patsubst %.c,$(BUILD)/host/%.o,$(notdir $(KERN_SRCS))) \
    $(BUILD)/host/lantern_host_test.o

HOST_DOOM_ISOLATED_OBJS := \
    $(BUILD)/host_dg/w_file_lantern.o \
    $(BUILD)/host_dg/s5ii_sound.o \
    $(patsubst %.c,$(BUILD)/host_dg/%.o,$(DOOM_SRCS))

.PHONY: all clean audit test hil scan-test sound-preview-test prores-patch verify-patch s5raw-test b15-test lxdump-test memsnap-test

all: $(BUILD)/lantern_loader_payload.bin $(BUILD)/lantern_btn_boot_stub.bin $(BUILD)/BULB.TXT $(BUILD)/lantern_host_test audit test hil

$(BUILD) $(BUILD)/a64 $(BUILD)/a64_dg $(BUILD)/host $(BUILD)/host_dg:
	mkdir -p $@

# --- T1 volatile ProRes RAW table patch (<= 720 B cave) ---
$(BUILD)/prores_raw_patch.bin: patches/prores_raw_patch.S | $(BUILD)
	$(CLANG) --target=aarch64-none-elf -c $< -o $(BUILD)/prores_raw_patch.o
	$(OBJCOPY) -O binary $(BUILD)/prores_raw_patch.o $@
	@sz=$$(wc -c < $@); echo "prores_raw_patch: $$sz B (cave limit 720 B)"; test $$sz -le 720

prores-patch: $(BUILD)/prores_raw_patch.bin

verify-patch: prores-patch
	$(PYTHON) tools/verify_prores_raw_patch.py
	$(PYTHON) tools/verify_patch_payload.py

s5raw-test:
	$(PYTHON) tools/s5raw_container.py --selftest

lxdump-test:
	$(PYTHON) tools/lxdump_check.py --selftest

memsnap-test:
	$(PYTHON) -I tools/memsnap_diff.py --selftest

b15-test:
	$(PYTHON) tools/test_b15_video_nr_diff.py

# --- Stage-1 Cave Loader (<= 512 B) ---
$(BUILD)/lantern_loader_payload.bin: loader/lantern_loader_payload.s | $(BUILD)
	$(CLANG) --target=aarch64-none-elf -c $< -o $(BUILD)/loader.o
	$(OBJCOPY) -O binary $(BUILD)/loader.o $@
	@sz=$$(wc -c < $@); echo "lightbulb_loader: $$sz B (limit 512 B)"; test $$sz -le 512

# --- Volatile On-Demand AF-ON+DISP SD Boot Stub (<= 512 B, cave 0x1_1FCF_0000) ---
$(BUILD)/lantern_btn_boot_stub.bin: loader/lantern_btn_boot_stub.s | $(BUILD)
	$(CLANG) --target=aarch64-none-elf -c $< -o $(BUILD)/btn_boot_stub.o
	$(OBJCOPY) -O binary $(BUILD)/btn_boot_stub.o $@
	@sz=$$(wc -c < $@); echo "lightbulb_btn_boot_stub: $$sz B (limit 512 B)"; test $$sz -le 512

$(BUILD)/lantern_btn_boot_stub.h: $(BUILD)/lantern_btn_boot_stub.bin
	$(PYTHON) -c "import pathlib; b=pathlib.Path('$<').read_bytes(); pathlib.Path('$@').write_text('static const uint8_t g_lantern_btn_boot_stub[] = {'+','.join(str(x) for x in b)+'};\n')"

# --- AArch64 Kernel + Shell + Modules ---
$(BUILD)/a64/crt0.o: runtime/crt0.S | $(BUILD)/a64
	$(CLANG) --target=aarch64-none-elf -c $< -o $@

$(BUILD)/a64/lantern_libc.o: runtime/lantern_libc.c include/*.h | $(BUILD)/a64
	$(CLANG) $(A64_KERN_CFLAGS) -c $< -o $@

$(BUILD)/a64/kern_disp.o: kernel/kern_disp.c include/*.h | $(BUILD)/a64
	$(CLANG) $(A64_KERN_CFLAGS) -c $< -o $@

$(BUILD)/a64/kern_disp_own.o: kernel/kern_disp_own.c include/*.h | $(BUILD)/a64
	$(CLANG) $(A64_KERN_CFLAGS) -c $< -o $@

$(BUILD)/a64/kern_input.o: kernel/kern_input.c include/*.h $(BUILD)/lantern_btn_boot_stub.h | $(BUILD)/a64
	$(CLANG) $(A64_KERN_CFLAGS) -I$(BUILD) -c $< -o $@

$(BUILD)/a64/kern_broker.o: kernel/kern_broker.c include/*.h | $(BUILD)/a64
	$(CLANG) $(A64_KERN_CFLAGS) -c $< -o $@

$(BUILD)/a64/kern_instruments.o: kernel/kern_instruments.c include/*.h | $(BUILD)/a64
	$(CLANG) $(A64_KERN_CFLAGS) -c $< -o $@

$(BUILD)/a64/kern_raw_codec.o: kernel/kern_raw_codec.c include/*.h | $(BUILD)/a64
	$(CLANG) $(A64_KERN_CFLAGS) -O3 -mcpu=cortex-a53 -c $< -o $@

$(BUILD)/a64/s5raw2_codec.o: kernel/s5raw2_codec.c include/*.h | $(BUILD)/a64
	$(CLANG) $(A64_KERN_CFLAGS) -O3 -mcpu=cortex-a53 -c $< -o $@

$(BUILD)/a64/kern_raw_rec.o: kernel/kern_raw_rec.c include/*.h | $(BUILD)/a64
	$(CLANG) $(A64_KERN_CFLAGS) -c $< -o $@

$(BUILD)/a64/kern_recipe.o: kernel/kern_recipe.c include/*.h | $(BUILD)/a64
	$(CLANG) $(A64_KERN_CFLAGS) -c $< -o $@

$(BUILD)/a64/kern_scan.o: kernel/kern_scan.c include/*.h | $(BUILD)/a64
	$(CLANG) $(A64_KERN_CFLAGS) -c $< -o $@

$(BUILD)/a64/kern_modes.o: kernel/kern_modes.c kernel/kern_modes_data.h include/*.h | $(BUILD)/a64
	$(CLANG) $(A64_KERN_CFLAGS) -c $< -o $@

$(BUILD)/a64/kern_patches.o: kernel/kern_patches.c include/*.h | $(BUILD)/a64
	$(CLANG) $(A64_KERN_CFLAGS) -c $< -o $@

$(BUILD)/a64/lantern_scan.o: modules/lantern_scan.c include/*.h | $(BUILD)/a64
	$(CLANG) $(A64_KERN_CFLAGS) -c $< -o $@

$(BUILD)/a64/kern_main.o: kernel/kern_main.c include/*.h | $(BUILD)/a64
	$(CLANG) $(A64_KERN_CFLAGS) -c $< -o $@

$(BUILD)/a64/home_ui.o: shell/home_ui.c include/*.h | $(BUILD)/a64
	$(CLANG) $(A64_KERN_CFLAGS) -c $< -o $@

$(BUILD)/a64/mod_workbench.o: modules/mod_workbench.c include/*.h | $(BUILD)/a64
	$(CLANG) $(A64_KERN_CFLAGS) -c $< -o $@

$(BUILD)/a64/mod_inspector.o: modules/mod_inspector.c include/*.h | $(BUILD)/a64
	$(CLANG) $(A64_KERN_CFLAGS) -c $< -o $@

$(BUILD)/a64/mod_doom.o: modules/mod_doom.c include/*.h | $(BUILD)/a64
	$(CLANG) $(A64_KERN_CFLAGS) -c $< -o $@

$(BUILD)/a64/mod_settings.o: modules/mod_settings.c include/*.h | $(BUILD)/a64
	$(CLANG) $(A64_KERN_CFLAGS) -c $< -o $@

$(BUILD)/a64/mod_patches.o: modules/mod_patches.c include/*.h | $(BUILD)/a64
	$(CLANG) $(A64_KERN_CFLAGS) -c $< -o $@

$(BUILD)/a64/mod_raw.o: modules/mod_raw.c include/*.h | $(BUILD)/a64
	$(CLANG) $(A64_KERN_CFLAGS) -c $< -o $@

$(BUILD)/a64/mod_sound_preview.o: modules/mod_sound_preview.c include/*.h | $(BUILD)/a64
	$(CLANG) $(A64_KERN_CFLAGS) -c $< -o $@

$(BUILD)/a64/mod_dprobe.o: modules/mod_dprobe.c include/*.h | $(BUILD)/a64
	$(CLANG) $(A64_KERN_CFLAGS) -c $< -o $@

# --- AArch64 Isolated Doom Objects ---
$(BUILD)/a64_dg/w_file_lantern.o: modules/w_file_lantern.c include/*.h | $(BUILD)/a64_dg
	$(CLANG) $(A64_DOOM_CFLAGS) -c $< -o $@.tmp
	$(OBJCOPY) --rename-section .data=doom_data --rename-section .bss=doom_bss $@.tmp $@
	rm -f $@.tmp

$(BUILD)/a64_dg/s5ii_sound.o: $(DOOM_DIR)/s5ii_sound.c $(DOOM_DIR)/s5ii_sound.h | $(BUILD)/a64_dg
	$(CLANG) $(A64_DOOM_CFLAGS) -c $< -o $@.tmp
	$(OBJCOPY) --rename-section .data=doom_data --rename-section .bss=doom_bss $@.tmp $@
	rm -f $@.tmp

$(BUILD)/a64_dg/%.o: $(DG_DIR)/%.c | $(BUILD)/a64_dg
	$(CLANG) $(A64_DOOM_CFLAGS) -c $< -o $@.tmp
	$(OBJCOPY) --rename-section .data=doom_data --rename-section .bss=doom_bss $@.tmp $@
	rm -f $@.tmp

$(BUILD)/BULB.elf: $(A64_KERN_OBJS) $(A64_DOOM_ISOLATED_OBJS) linker.ld
	$(LLD) -T linker.ld --gc-sections -Map=$(BUILD)/BULB.map -o $@ $(A64_KERN_OBJS) $(A64_DOOM_ISOLATED_OBJS)

$(BUILD)/BULB.TXT: $(BUILD)/BULB.elf
	$(OBJCOPY) -O binary $< $@
	@wc -c $@

# --- Host x86_64 Automated Release Test ---
$(BUILD)/host/lantern_libc.o: runtime/lantern_libc.c include/*.h | $(BUILD)/host
	$(CLANG) $(HOST_COMMON_FLAGS) -c $< -o $@

$(BUILD)/host/kern_disp.o: kernel/kern_disp.c include/*.h | $(BUILD)/host
	$(CLANG) $(HOST_COMMON_FLAGS) -c $< -o $@

$(BUILD)/host/kern_disp_own.o: kernel/kern_disp_own.c include/*.h | $(BUILD)/host
	$(CLANG) $(HOST_COMMON_FLAGS) -c $< -o $@

$(BUILD)/host/kern_input.o: kernel/kern_input.c include/*.h $(BUILD)/lantern_btn_boot_stub.h | $(BUILD)/host
	$(CLANG) $(HOST_COMMON_FLAGS) -I$(BUILD) -c $< -o $@

$(BUILD)/host/kern_broker.o: kernel/kern_broker.c include/*.h | $(BUILD)/host
	$(CLANG) $(HOST_COMMON_FLAGS) -c $< -o $@

$(BUILD)/host/kern_instruments.o: kernel/kern_instruments.c include/*.h | $(BUILD)/host
	$(CLANG) $(HOST_COMMON_FLAGS) -c $< -o $@

$(BUILD)/host/kern_raw_codec.o: kernel/kern_raw_codec.c include/*.h | $(BUILD)/host
	$(CLANG) $(HOST_COMMON_FLAGS) -c $< -o $@

$(BUILD)/host/s5raw2_codec.o: kernel/s5raw2_codec.c include/*.h | $(BUILD)/host
	$(CLANG) $(HOST_COMMON_FLAGS) -O3 -c $< -o $@

$(BUILD)/host/kern_raw_rec.o: kernel/kern_raw_rec.c include/*.h | $(BUILD)/host
	$(CLANG) $(HOST_COMMON_FLAGS) -c $< -o $@

$(BUILD)/host/kern_recipe.o: kernel/kern_recipe.c include/*.h | $(BUILD)/host
	$(CLANG) $(HOST_COMMON_FLAGS) -c $< -o $@

$(BUILD)/host/kern_scan.o: kernel/kern_scan.c include/*.h | $(BUILD)/host
	$(CLANG) $(HOST_COMMON_FLAGS) -c $< -o $@

$(BUILD)/host/kern_modes.o: kernel/kern_modes.c kernel/kern_modes_data.h include/*.h | $(BUILD)/host
	$(CLANG) $(HOST_COMMON_FLAGS) -c $< -o $@

$(BUILD)/host/kern_patches.o: kernel/kern_patches.c include/*.h | $(BUILD)/host
	$(CLANG) $(HOST_COMMON_FLAGS) -c $< -o $@

$(BUILD)/host/lantern_scan.o: modules/lantern_scan.c include/*.h | $(BUILD)/host
	$(CLANG) $(HOST_COMMON_FLAGS) -c $< -o $@

$(BUILD)/host/kern_main.o: kernel/kern_main.c include/*.h | $(BUILD)/host
	$(CLANG) $(HOST_COMMON_FLAGS) -c $< -o $@

$(BUILD)/host/home_ui.o: shell/home_ui.c include/*.h | $(BUILD)/host
	$(CLANG) $(HOST_COMMON_FLAGS) -c $< -o $@

$(BUILD)/host/mod_workbench.o: modules/mod_workbench.c include/*.h | $(BUILD)/host
	$(CLANG) $(HOST_COMMON_FLAGS) -c $< -o $@

$(BUILD)/host/mod_inspector.o: modules/mod_inspector.c include/*.h | $(BUILD)/host
	$(CLANG) $(HOST_COMMON_FLAGS) -c $< -o $@

$(BUILD)/host/mod_doom.o: modules/mod_doom.c include/*.h | $(BUILD)/host
	$(CLANG) $(HOST_COMMON_FLAGS) -c $< -o $@

$(BUILD)/host/mod_settings.o: modules/mod_settings.c include/*.h | $(BUILD)/host
	$(CLANG) $(HOST_COMMON_FLAGS) -c $< -o $@

$(BUILD)/host/mod_patches.o: modules/mod_patches.c include/*.h | $(BUILD)/host
	$(CLANG) $(HOST_COMMON_FLAGS) -c $< -o $@

$(BUILD)/host/mod_raw.o: modules/mod_raw.c include/*.h | $(BUILD)/host
	$(CLANG) $(HOST_COMMON_FLAGS) -c $< -o $@

$(BUILD)/host/mod_sound_preview.o: modules/mod_sound_preview.c include/*.h | $(BUILD)/host
	$(CLANG) $(HOST_COMMON_FLAGS) -c $< -o $@

$(BUILD)/host/mod_dprobe.o: modules/mod_dprobe.c include/*.h | $(BUILD)/host
	$(CLANG) $(HOST_COMMON_FLAGS) -c $< -o $@

$(BUILD)/host/lantern_host_test.o: host_test/lantern_host_test.c include/*.h | $(BUILD)/host
	$(CLANG) $(HOST_COMMON_FLAGS) -c $< -o $@

$(BUILD)/host_dg/w_file_lantern.o: modules/w_file_lantern.c include/*.h | $(BUILD)/host_dg
	$(CLANG) $(HOST_COMMON_FLAGS) -c $< -o $@.tmp
	$(OBJCOPY) --rename-section .data=doom_data --rename-section .bss=doom_bss $@.tmp $@
	rm -f $@.tmp

$(BUILD)/host_dg/s5ii_sound.o: $(DOOM_DIR)/s5ii_sound.c $(DOOM_DIR)/s5ii_sound.h | $(BUILD)/host_dg
	$(CLANG) $(HOST_COMMON_FLAGS) -c $< -o $@.tmp
	$(OBJCOPY) --rename-section .data=doom_data --rename-section .bss=doom_bss $@.tmp $@
	rm -f $@.tmp

$(BUILD)/host_dg/%.o: $(DG_DIR)/%.c | $(BUILD)/host_dg
	$(CLANG) $(HOST_COMMON_FLAGS) -c $< -o $@.tmp
	$(OBJCOPY) --rename-section .data=doom_data --rename-section .bss=doom_bss $@.tmp $@
	rm -f $@.tmp

$(BUILD)/lantern_host_test: $(HOST_KERN_OBJS) $(HOST_DOOM_ISOLATED_OBJS)
	$(CLANG) -o $@ $(HOST_KERN_OBJS) $(HOST_DOOM_ISOLATED_OBJS) -lm

$(BUILD)/host/scan_host_test: modules/lantern_scan.c host_test/scan_host_test.c include/lantern_scan.h | $(BUILD)/host
	$(CLANG) $(HOST_COMMON_FLAGS) -o $@ modules/lantern_scan.c host_test/scan_host_test.c

$(BUILD)/host/sound_preview_test: modules/mod_sound_preview.c host_test/sound_preview_test.c include/*.h | $(BUILD)/host
	$(CLANG) $(HOST_COMMON_FLAGS) -o $@ modules/mod_sound_preview.c host_test/sound_preview_test.c

sound-preview-test: $(BUILD)/host/sound_preview_test
	./$(BUILD)/host/sound_preview_test

scan-test: $(BUILD)/host/scan_host_test
	./$(BUILD)/host/scan_host_test

audit: $(BUILD)/BULB.TXT $(BUILD)/lantern_loader_payload.bin
	$(PYTHON) tools/verify_layout.py

test: $(BUILD)/lantern_host_test sound-preview-test
	./$(BUILD)/lantern_host_test ../doom/freedoom1.wad

hil: $(BUILD)/BULB.TXT $(BUILD)/lantern_loader_payload.bin $(BUILD)/lantern_host_test
	$(PYTHON) tools/hil_test.py

clean:
	rm -rf $(BUILD)
