TARGET   = kernel.bin
BUILD    = build
SRCDIRS  = . ../drivers ../fs ../ui
INCLUDES = -I../common $(addprefix -I,$(SRCDIRS))

CSRC     = $(foreach d,$(SRCDIRS),$(wildcard $(d)/*.c))
ASMSRC   = $(wildcard *.asm)
OBJS     = $(addprefix $(BUILD)/,$(notdir $(CSRC:.c=.o) $(ASMSRC:.asm=.o)))

ARCHFLAGS = -mno-mmx -mno-sse -mno-sse2
CFLAGS    = $(INCLUDES) -ffreestanding -fno-stack-protector -fno-pic -mno-red-zone -m64 -Wall -MMD -MP

vpath %.c $(SRCDIRS)

all: $(TARGET)

$(BUILD):
	mkdir -p $(BUILD)

$(BUILD)/idt.o $(BUILD)/hda.o: ARCHFLAGS = -mgeneral-regs-only

$(BUILD)/%.o: %.c | $(BUILD)
	gcc $(CFLAGS) $(ARCHFLAGS) -c $< -o $@

$(BUILD)/%.o: %.asm | $(BUILD)
	nasm -f elf64 $< -o $@

kernel.elf: $(OBJS) linker.ld
	ld -T linker.ld -o kernel.elf $(OBJS)

$(TARGET): kernel.elf
	objcopy -O binary kernel.elf $(TARGET)

clean:
	rm -rf $(BUILD) kernel.elf $(TARGET)

-include $(wildcard $(BUILD)/*.d)

.PHONY: all clean
