CC ?= gcc
LD ?= ld
CFLAGS := -m64 -ffreestanding -fno-pie -fno-stack-protector -mno-red-zone -mgeneral-regs-only -mcmodel=kernel -nostdlib -O2 -Wall -Wextra
LDFLAGS := -m elf_x86_64 -T linker.ld -nostdlib -z max-page-size=0x1000

OUT_DIR ?= ../../build
TARGET := $(OUT_DIR)/hangar-pvh-shim.elf
QNX_TARGET := $(OUT_DIR)/hangar-qnx-pvh.elf

all: $(TARGET)

$(OUT_DIR):
	mkdir -p $(OUT_DIR)

$(TARGET): pvh_entry.S pvh_boot.c linker.ld | $(OUT_DIR)
	$(CC) $(CFLAGS) -c pvh_entry.S -o $(OUT_DIR)/pvh_entry.o
	$(CC) $(CFLAGS) -c pvh_boot.c -o $(OUT_DIR)/pvh_boot.o
	$(LD) $(LDFLAGS) $(OUT_DIR)/pvh_entry.o $(OUT_DIR)/pvh_boot.o -o $(TARGET)

qnx-pvh: $(OUT_DIR)/hangar-microvm.ifs pvh_entry.S pvh_boot.c linker_qnx.ld | $(OUT_DIR)
	$(eval QNX_ENTRY := $(shell readelf -h $(OUT_DIR)/hangar-microvm.ifs | awk '/Entry point address:/ {print $$4}'))
	dd if=$(OUT_DIR)/hangar-microvm.ifs of=$(OUT_DIR)/qnx_payload.bin bs=512 skip=1 status=none
	objcopy -I binary -O elf64-x86-64 -B i386:x86-64 --rename-section .data=.qnx_ifs,alloc,load,contents,code $(OUT_DIR)/qnx_payload.bin $(OUT_DIR)/qnx_payload.o
	$(CC) $(CFLAGS) -c pvh_entry.S -o $(OUT_DIR)/pvh_entry.o
	$(CC) $(CFLAGS) -DQNX_HANDOFF=1 -DQNX_ENTRY=$(QNX_ENTRY) -c pvh_boot.c -o $(OUT_DIR)/pvh_boot_qnx.o
	$(LD) -m elf_x86_64 -T linker_qnx.ld -nostdlib -z max-page-size=0x1000 -z noexecstack --no-warn-rwx-segments $(OUT_DIR)/pvh_entry.o $(OUT_DIR)/pvh_boot_qnx.o $(OUT_DIR)/qnx_payload.o -o $(QNX_TARGET)

clean:
	rm -f $(OUT_DIR)/pvh_entry.o $(OUT_DIR)/pvh_boot.o $(OUT_DIR)/pvh_boot_qnx.o $(OUT_DIR)/qnx_payload.bin $(OUT_DIR)/qnx_payload.o $(TARGET) $(QNX_TARGET)

.PHONY: all qnx-pvh clean
