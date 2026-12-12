# Cross-build for QNX 8.0 x86_64. Needs the SDP environment (qcc on PATH). Output stays in build/, never committed.
QCC = qcc -Vgcc_ntox86_64
CFLAGS = -std=gnu11 -Wall -Wextra -Werror -O2 -fstack-protector-strong -D_FORTIFY_SOURCE=2 $(EXTRA_CFLAGS)
ROOT = ..
SRC = src/main.c src/log.c src/pci.c src/irq.c src/dma.c src/resmgr.c src/jobs.c src/modes.c src/smmu.c src/plugin_simnpu.c src/devcore.c \
      $(ROOT)/core/qcel_devctl.c $(ROOT)/core/modes_core.c $(ROOT)/core/jobtab.c $(ROOT)/core/queue.c $(ROOT)/core/cost.c $(ROOT)/core/sched.c $(ROOT)/core/errmap.c $(ROOT)/core/validator.c $(ROOT)/core/pairing.c \
      $(ROOT)/confine/manifest.c

BUILD ?= build

$(BUILD)/qcel-server: $(SRC) $(wildcard src/*.h $(ROOT)/core/*.h $(ROOT)/lib/include/qcel/*.h)
	@mkdir -p $(BUILD)
	$(QCC) $(CFLAGS) -o $@ $(SRC) -lpci -lslog2 -lsecpol -lsmmu

clean:
	rm -rf build

.PHONY: clean
