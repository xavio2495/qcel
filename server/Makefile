# Cross-build for QNX 8.0 x86_64. Needs the SDP environment (qcc on PATH). Output stays in build/, never committed.
QCC = qcc -Vgcc_ntox86_64
CFLAGS = -std=gnu11 -Wall -Wextra -Werror -O2 -fstack-protector-strong -D_FORTIFY_SOURCE=2 $(EXTRA_CFLAGS)
ROOT = ..
SRC = src/main.c src/log.c src/resmgr.c src/jobs.c src/modes.c src/smmu.c src/plugin_simnpu.c src/devcore.c \
      $(ROOT)/core/qcel_devctl.c $(ROOT)/core/modes_core.c $(ROOT)/core/jobtab.c $(ROOT)/core/queue.c $(ROOT)/core/cost.c $(ROOT)/core/sched.c $(ROOT)/core/errmap.c $(ROOT)/core/validator.c $(ROOT)/core/pairing.c \
      $(ROOT)/confine/manifest.c $(ROOT)/confine/qnx/corral_log.c $(ROOT)/confine/qnx/corral_pci.c $(ROOT)/confine/qnx/corral_irq.c $(ROOT)/confine/qnx/corral_dma.c

BUILD ?= build

# DEVELOPMENT ONLY: `make RPC_DEV=1` builds the rpc-accel plug-in (jobs run on a host process over an authenticated link). The
# production and packaging builds never set it, and their binaries contain none of this code.
ifdef RPC_DEV
SRC += src/plugin_rpc.c $(ROOT)/rpcdev/link.c $(ROOT)/rpcdev/client.c $(ROOT)/core/rpc_proto.c
CFLAGS += -DQCEL_RPC_DEV
LIBS = -lcrypto -lsocket
endif

$(BUILD)/qcel-server: $(SRC) $(wildcard src/*.h $(ROOT)/core/*.h $(ROOT)/lib/include/qcel/*.h)
	@mkdir -p $(BUILD)
	$(QCC) $(CFLAGS) -o $@ $(SRC) -lpci -lslog2 -lsecpol -lsmmu $(LIBS)

clean:
	rm -rf build

.PHONY: clean
