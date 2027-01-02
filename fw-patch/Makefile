# make           the two images in use: phase 7 and phase 8
# make all-phases  also the earlier steps (2 to 6), needed by verify
# make -j4 verify  byte diff, disassembly and emulation of all images, in four parts (makes ./venv with capstone and unicorn the first time)
# make prebuilt  copy the compiled patches to prebuilt/ (then update ../fw/SHA256SUMS too)
# STOCK is your own copy of Broadcom's firmware. It is not in this repository. patch.py checks its hash.
STOCK  ?= $(firstword $(wildcard stock.bin /lib/firmware/brcm/brcmfmac4356A3-pcie.bin) stock.bin)
CROSS  ?= arm-none-eabi-
PY     ?= python3
B      := build
NAME   := brcmfmac4356A3-pcie

PATCH_BASE := 0x20E7E0
END3 := 0x20E900
END4 := 0x20EC00
END5 := 0x20F400
END6 := 0x20F800
END7 := 0x210000
END8 := 0x211800
CFLAGS := -mcpu=cortex-r4 -mthumb -Os -Wall -Wextra -Werror -ffreestanding \
          -fno-builtin -fno-pic -ffunction-sections -mno-unaligned-access -nostdlib

all: phase7 phase8
phase2: $(B)/$(NAME).phase2.bin
phase3: $(B)/$(NAME).phase3.bin
all-phases: phase2 phase3 phase4 phase5 phase6 phase7 phase8
phase4: $(B)/$(NAME).phase4.bin
phase5: $(B)/$(NAME).phase5.bin
phase6: $(B)/$(NAME).phase6.bin
phase7: $(B)/$(NAME).phase7.bin
phase8: $(B)/$(NAME).phase8.bin
$(B)/phase7.elf $(B)/phase8.elf: src/tune_draft.c

$(B)/phase%.elf: src/phase%.c src/fpv_ioctl.h src/patch.ld Makefile | $(B)
	$(CROSS)gcc $(CFLAGS) -T src/patch.ld -Wl,--defsym=PATCH_BASE=$(PATCH_BASE) \
	  -Wl,--defsym=PATCH_END=$(END$*) -Wl,--build-id=none -o $@ $<

$(B)/phase%.patch: $(B)/phase%.elf
	$(CROSS)objcopy -O binary $< $@

# The work area of 0x719 (WORK in phase8.c) lies behind the code and inside the same space, so the linker script alone would not notice an overlap.
WORK8 := 0x2110A0
# saves 60 bytes; the other phases stay as they are, byte for byte
$(B)/phase8.elf: CFLAGS += -fno-caller-saves
$(B)/phase8.patch: $(B)/phase8.elf
	$(CROSS)objcopy -O binary $< $@
	@n=$$(stat -c %s $@); m=$$(($(WORK8) - $(PATCH_BASE))); echo "phase 8: $$n of $$m bytes"; test $$n -le $$m || { rm -f $@; echo "phase 8 reaches into its work area"; exit 1; }

$(B)/$(NAME).phase2.bin: tools/patch.py $(STOCK) | $(B)
	$(PY) tools/patch.py 2 $(STOCK) $@
$(B)/$(NAME).phase3.bin: $(B)/phase3.patch tools/patch.py $(STOCK)
	$(PY) tools/patch.py 3 $(STOCK) $@ $< $(END3)
$(B)/$(NAME).phase4.bin: $(B)/phase4.patch tools/patch.py $(STOCK)
	$(PY) tools/patch.py 4 $(STOCK) $@ $< $(END4)

PARTS := base 6 7 8
verify: $(PARTS:%=verify-%)
	@echo "all parts passed"
verify-%: all-phases | venv
	venv/bin/python tools/verify.py $(STOCK) $(B)/$(NAME) $* > $(B)/verify-$*.txt 2>&1 || { grep -E '^FAIL|Error' $(B)/verify-$*.txt; exit 1; }
	@grep -c '^PASS' $(B)/verify-$*.txt | sed 's/$$/ checks passed, part $*/'
venv:
	python3 -m venv venv && venv/bin/pip install capstone==5.0.9 unicorn==2.1.4
prebuilt: phase7 phase8
	cp $(B)/phase7.patch $(B)/phase8.patch prebuilt/

$(B)/$(NAME).phase5.bin: $(B)/phase5.patch tools/patch.py $(STOCK)
	$(PY) tools/patch.py 5 $(STOCK) $@ $< $(END5)

$(B)/$(NAME).phase6.bin: $(B)/phase6.patch tools/patch.py $(STOCK)
	$(PY) tools/patch.py 6 $(STOCK) $@ $< $(END6)

$(B)/$(NAME).phase7.bin: $(B)/phase7.patch tools/patch.py $(STOCK)
	$(PY) tools/patch.py 7 $(STOCK) $@ $< $(END7)

$(B)/$(NAME).phase8.bin: $(B)/phase8.patch tools/patch.py $(STOCK)
	$(PY) tools/patch.py 8 $(STOCK) $@ $< $(END8)

$(B):
	mkdir -p $@
clean:
	rm -rf $(B)
.PHONY: all all-phases prebuilt phase2 phase3 phase8 phase4 phase5 phase6 phase7 verify clean
.SECONDARY:

# make -j8 model OLD=image.bin: 0x719 op 15 and 17, the real code against a model of recorder, frame maker and DMA (model/sim.c). OLD: an image
# whose op 11 and 15 must behave exactly the same. Says nothing about what the real chip does with its registers.
model/sim: model/sim.c model/build.sh | venv
	bash model/build.sh
model: phase8 model/sim
	bash model/stream.sh $(abspath $(B)/$(NAME).phase8.bin)
	$(if $(OLD),bash model/same.sh $(abspath $(OLD)) $(abspath $(B)/$(NAME).phase8.bin))
	bash model/mutants.sh $(abspath $(STOCK))
	$(PY) model/fuzz.py $(abspath $(B)/$(NAME).phase8.bin) 600
	$(PY) model/e40_test.py
.PHONY: model
