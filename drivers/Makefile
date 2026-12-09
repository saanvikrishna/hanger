QCC ?= qcc -Vgcc_ntox86_64
CFLAGS ?= -O2 -Wall -Wextra -Icommon
LDFLAGS ?= -ldrvr

OUT_DIR ?= ../build/qnx

all: $(OUT_DIR)/hangar-blk $(OUT_DIR)/hangar-net $(OUT_DIR)/hangar-agent $(OUT_DIR)/hangar-ser

$(OUT_DIR):
	mkdir -p $(OUT_DIR)

$(OUT_DIR)/hangar-blk: common/virtio_mmio.c virtio-blk/virtio_blk.c | $(OUT_DIR)
	$(QCC) $(CFLAGS) common/virtio_mmio.c virtio-blk/virtio_blk.c $(LDFLAGS) -o $@

$(OUT_DIR)/hangar-net: common/virtio_mmio.c virtio-net/virtio_net.c | $(OUT_DIR)
	$(QCC) $(CFLAGS) common/virtio_mmio.c virtio-net/virtio_net.c $(LDFLAGS) -o $@

$(OUT_DIR)/hangar-agent: common/virtio_mmio.c agent/hangar_agent.c | $(OUT_DIR)
	$(QCC) $(CFLAGS) common/virtio_mmio.c agent/hangar_agent.c $(LDFLAGS) -o $@

$(OUT_DIR)/hangar-ser: serial/hangar_ser.c | $(OUT_DIR)
	$(QCC) $(CFLAGS) serial/hangar_ser.c $(LDFLAGS) -o $@

clean:
	rm -rf $(OUT_DIR)

.PHONY: all clean
