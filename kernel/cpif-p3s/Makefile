# SPDX-License-Identifier: GPL-2.0
#
# Usage (cross build against a prepared kernel build directory):
#   make KDIR=<kernel source> O=<kernel build dir> ARCH=arm64 \
#        CROSS_COMPILE=aarch64-linux-gnu-
# or directly:
#   make -C <kernel source> O=<kernel build dir> ARCH=arm64 \
#        CROSS_COMPILE=aarch64-linux-gnu- M=$PWD modules

ifneq ($(KERNELRELEASE),)
include $(src)/Kbuild
else
KDIR ?= /lib/modules/$(shell uname -r)/build

modules clean:
	$(MAKE) -C $(KDIR) $(if $(O),O=$(O)) M=$(CURDIR) $@

.PHONY: modules clean
endif
