# MicroPython native module (.mpy) of OpenLibCLI.
#
# The engine is the repository's cli/. A natmod links its own C library: picolibc, built
# without thread-local storage (which the natmod linker, mpy_ld, cannot link) by
# scripts/build_picolibc_natmod.sh. Build on Linux / WSL with scripts/build_natmod.sh, which
# sets MPY_DIR: the MicroPython source of the release the board runs.

ENGINE_DIR = ../../../../../cli
PICOLIBC_DIR = $(abspath picolibc)

MOD = openlibcli

# The engine's sources are found through vpath, so their objects stay in $(BUILD).
SRC = modopenlibcli.c cli.c cli_args_parse.c
vpath %.c $(ENGINE_DIR) $(ENGINE_DIR)/utils

CFLAGS += -I$(ENGINE_DIR)
CFLAGS += -I$(ENGINE_DIR)/config
CFLAGS += -I$(ENGINE_DIR)/utils

# Reduce stack-hungry buffers for microcontroller native code
CFLAGS += -DCLI_MAX_OUTPUT_BUF=128
CFLAGS += -DCLI_MAX_PROMPT_LEN=32
CFLAGS += -DCLI_MAX_MODE_NAME_LEN=16
CFLAGS += -DCLI_MAX_BANNER_LEN=128

BUILD = build/$(ARCH)

ARM_ARCHS = armv6m armv7m armv7emsp armv7emdp

.PHONY: arm-all
arm-all:
	$(MAKE) clean
	@set -e; for a in $(ARM_ARCHS); do $(MAKE) ARCH=$$a dist/$(MOD)-$$a.mpy; done

ifeq ($(ARCH),)
.PHONY: clean
clean:
	rm -rf build $(MOD).mpy dist/$(MOD)-*.mpy .mpy_ld_cache-*
else
ifeq ($(MPY_DIR),)
$(error MPY_DIR is not set: the MicroPython source of the release the board runs)
endif
ifeq ($(wildcard $(PICOLIBC_DIR)/picolibc.specs),)
$(error picolibc for the natmod is not built: run scripts/build_picolibc_natmod.sh (Linux / WSL))
endif
# picolibc's headers
CFLAGS += -specs=$(PICOLIBC_DIR)/picolibc.specs

include $(MPY_DIR)/py/dynruntime.mk

# Link libgcc and the natmod's picolibc for this architecture's multilib (not
# dynruntime.mk's LINK_RUNTIME, which finds the toolchain's own C library).
PICOLIBC_MULTIDIR := $(shell $(CROSS)gcc $(CFLAGS_ARCH) -print-multi-directory)
MPY_LD_FLAGS += -l$(realpath $(shell $(CROSS)gcc $(CFLAGS_ARCH) --print-libgcc-file-name))
MPY_LD_FLAGS += -l$(PICOLIBC_DIR)/lib/$(PICOLIBC_MULTIDIR)/libc.a

dist/$(MOD)-$(ARCH).mpy: $(MOD).mpy
	$(Q)mkdir -p dist
	$(Q)cp $< $@

CLEAN_EXTRA += dist/$(MOD)-*.mpy
endif
