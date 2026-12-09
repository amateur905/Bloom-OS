OUT        = flash
ZIP_FLASH  = bloom-flash.zip
ZIP_GITHUB = bloom-github.zip
OVMF_CODE ?= /usr/share/OVMF/OVMF_CODE_4M.fd
OVMF_VARS ?= /usr/share/OVMF/OVMF_VARS_4M.fd

all: flash

bootloader:
	$(MAKE) -C bootloader

kernel:
	$(MAKE) -C kernel

modules:
	$(MAKE) -C modules

flash: bootloader kernel modules
	rm -rf $(OUT)
	mkdir -p $(OUT)/EFI/BOOT $(OUT)/BLOOM
	cp bootloader/main.efi $(OUT)/EFI/BOOT/BOOTX64.EFI
	cp kernel/kernel.bin $(OUT)/KERNEL.BIN
	cp modules/MODULES.CFG $(OUT)/BLOOM/
	cp modules/*.MOD $(OUT)/BLOOM/ 2>/dev/null || true
	cp modules/out/*.BDR modules/out/*.BAP $(OUT)/BLOOM/ 2>/dev/null || true

zip-flash: flash
	rm -f $(ZIP_FLASH)
	cd $(OUT) && zip -qr ../$(ZIP_FLASH) EFI KERNEL.BIN BLOOM

zip-github: clean
	rm -f $(ZIP_GITHUB)
	cd .. && zip -qr bloom/$(ZIP_GITHUB) bloom -x 'bloom/*.zip' -x '*/__pycache__/*'

run: flash
	cp $(OVMF_VARS) /tmp/bloom_vars.fd
	qemu-system-x86_64 -machine q35 -m 512 \
		-drive if=pflash,format=raw,readonly=on,file=$(OVMF_CODE) \
		-drive if=pflash,format=raw,file=/tmp/bloom_vars.fd \
		-drive format=raw,file=fat:rw:$(OUT)

clean:
	$(MAKE) -C bootloader clean
	$(MAKE) -C kernel clean
	$(MAKE) -C modules clean
	rm -rf $(OUT) $(ZIP_FLASH)

.PHONY: all bootloader kernel modules flash zip-flash zip-github run clean
