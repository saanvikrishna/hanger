QCC ?= qcc -Vgcc_ntox86_64
CFLAGS ?= -O2 -Wall -Wextra -Icommon
LDFLAGS ?= -ldrvr

OUT_DIR ?= ../build/qnx

DEVS_INC ?= $(QNX_TARGET)/usr/include/devs
IOSOCK_CFLAGS = -O2 -fPIC -D__FreeBSD__ -D_KERNEL -DHAVE_KERNEL_OPTION_HEADERS -D__EXT -std=iso9899:1999 -fno-builtin-log -fno-strict-aliasing -fwrapv \
	-DSMP -DEARLY_AP_STARTUP -DVIMAGE -DALTQ -DDEV_NETMAP -D_STRINGS_H_INCLUDED -D_UNISTD_H_INCLUDED \
	-I$(DEVS_INC) -I$(DEVS_INC)/contrib/ck/include -I$(DEVS_INC)/include_x86_64 -I$(DEVS_INC)/qnx -I$(DEVS_INC)/qnx-gen -I$(DEVS_INC)/sys-nto

all: $(OUT_DIR)/hangar-blk $(OUT_DIR)/hangar-net $(OUT_DIR)/hangar-agent $(OUT_DIR)/hangar-ser $(OUT_DIR)/devs-vtnet_mmio.so

$(OUT_DIR):
	mkdir -p $(OUT_DIR)

$(OUT_DIR)/hangar-blk: common/virtio_mmio.c virtio-blk/virtio_blk.c | $(OUT_DIR)
	$(QCC) $(CFLAGS) common/virtio_mmio.c virtio-blk/virtio_blk.c $(LDFLAGS) -o $@

$(OUT_DIR)/hangar-net: common/virtio_mmio.c virtio-net/virtio_net.c | $(OUT_DIR)
	$(QCC) $(CFLAGS) common/virtio_mmio.c virtio-net/virtio_net.c $(LDFLAGS) -o $@

$(OUT_DIR)/hangar-agent: common/virtio_mmio.c agent/hangar_agent.c | $(OUT_DIR)
	$(QCC) $(CFLAGS) common/virtio_mmio.c agent/hangar_agent.c $(LDFLAGS) -lsocket -o $@

$(OUT_DIR)/hangar-ser: serial/hangar_ser.c | $(OUT_DIR)
	$(QCC) $(CFLAGS) serial/hangar_ser.c $(LDFLAGS) -o $@

$(OUT_DIR)/vtnet_mmio_hw.o: devs-vtnet_mmio/vtnet_mmio_hw.c common/virtio_mmio.c | $(OUT_DIR)
	$(QCC) $(CFLAGS) -fPIC -c devs-vtnet_mmio/vtnet_mmio_hw.c -o $(OUT_DIR)/vtnet_mmio_hw.o

$(OUT_DIR)/vtnet_virtio_mmio.o: common/virtio_mmio.c | $(OUT_DIR)
	$(QCC) $(CFLAGS) -fPIC -c common/virtio_mmio.c -o $(OUT_DIR)/vtnet_virtio_mmio.o

$(OUT_DIR)/vtnet_iosock.o: devs-vtnet_mmio/vtnet_iosock.c | $(OUT_DIR)
	$(QCC) $(IOSOCK_CFLAGS) -c devs-vtnet_mmio/vtnet_iosock.c -o $(OUT_DIR)/vtnet_iosock.o

$(OUT_DIR)/devs-vtnet_mmio.so: $(OUT_DIR)/vtnet_iosock.o $(OUT_DIR)/vtnet_mmio_hw.o $(OUT_DIR)/vtnet_virtio_mmio.o | $(OUT_DIR)
	$(QCC) -shared $(OUT_DIR)/vtnet_iosock.o $(OUT_DIR)/vtnet_mmio_hw.o $(OUT_DIR)/vtnet_virtio_mmio.o $(LDFLAGS) -o $@

clean:
	rm -rf $(OUT_DIR)

.PHONY: all clean
