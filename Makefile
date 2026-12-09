# HANGAR Root Makefile

.PHONY: all pvh test-virtio qnx-drivers qnx-ifs clean

all: pvh test-virtio

pvh:
	$(MAKE) -C bsp/pvh_shim

test-virtio:
	mkdir -p build
	gcc -O2 -Wall -Wextra -Idrivers/common tests/test_virtio.c drivers/common/virtio_mmio.c -o build/test_virtio
	./build/test_virtio

qnx-drivers:
	$(MAKE) -C drivers

qnx-ifs: qnx-drivers
	mkdir -p build
	mkifs -v bsp/microvm.build build/hangar-microvm.ifs

clean:
	$(MAKE) -C bsp/pvh_shim clean
	$(MAKE) -C drivers clean
	rm -rf build
