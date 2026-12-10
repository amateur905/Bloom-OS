OUT      = out
CFLAGS   = -I../common -Iinclude -include hidden.h -ffreestanding -fPIC -fvisibility=hidden -fno-plt -fno-stack-protector \
           -fno-asynchronous-unwind-tables -mno-red-zone -mno-mmx -mno-sse -mno-sse2 -m64 -Os -Wall
LDFLAGS  = -N -z norelro -z noexecstack --no-warn-rwx-segments --emit-relocs -T blm.ld

DRIVERS  = $(notdir $(wildcard drivers/*))
APPS     = $(notdir $(wildcard apps/*))
TARGETS  = $(foreach d,$(DRIVERS),$(OUT)/$(call up,$(d)).BDR) $(foreach a,$(APPS),$(OUT)/$(call up,$(a)).BAP)
up       = $(shell echo $(1) | tr a-z A-Z)

all: $(TARGETS)

$(OUT):
	mkdir -p $(OUT)

$(OUT)/%.BDR: $(OUT)/%.drv.elf
	python3 ../tools/mkblm.py --kind driver --api $(API_$*) --name $* --info "$(INFO_$*)" $< $@

$(OUT)/%.BAP: $(OUT)/%.app.elf
	python3 ../tools/mkblm.py --kind program --api $(API_$*) --name $* --info "$(INFO_$*)" $< $@

.SECONDEXPANSION:
$(OUT)/%.drv.elf: $$(wildcard drivers/$$(shell echo $$* | tr A-Z a-z)/*.c) $$(wildcard drivers/$$(shell echo $$* | tr A-Z a-z)/*.h) blm.ld | $(OUT)
	rm -f $(OUT)/$*.drv.*.o
	for f in $(filter %.c,$^); do gcc $(CFLAGS) -Idrivers/$(shell echo $* | tr A-Z a-z) -c $$f -o $(OUT)/$*.drv.$$(basename $$f .c).o || exit 1; done
	ld $(LDFLAGS) -e module_init -o $@ $(OUT)/$*.drv.*.o

$(OUT)/%.app.elf: $$(wildcard apps/$$(shell echo $$* | tr A-Z a-z)/*.c) $$(wildcard apps/$$(shell echo $$* | tr A-Z a-z)/*.h) blm.ld | $(OUT)
	rm -f $(OUT)/$*.app.*.o
	for f in $(filter %.c,$^); do gcc $(CFLAGS) -Iapps/$(shell echo $* | tr A-Z a-z) -c $$f -o $(OUT)/$*.app.$$(basename $$f .c).o || exit 1; done
	ld $(LDFLAGS) -e program_main -o $@ $(OUT)/$*.app.*.o

API_HELLO = 1
INFO_HELLO = Sample driver and program for the BLM format
API_WINDEMO = 5
INFO_WINDEMO = Window API demo for the desktop
API_AHCI = 3
INFO_AHCI = SATA AHCI disk driver
API_NVME = 3
INFO_NVME = NVM Express disk driver
API_FAT32 = 4
INFO_FAT32 = FAT32 file system driver
API_EXFAT = 4
INFO_EXFAT = exFAT file system driver
API_NTFS = 4
INFO_NTFS = NTFS read-only file system driver
API_HDA = 2
INFO_HDA = Intel High Definition Audio driver

clean:
	rm -rf $(OUT)

.PHONY: all clean
