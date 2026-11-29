# The openlibcli module, for Makefile-based ports: USER_C_MODULES=<this folder's parent>
OPENLIBCLI_MOD_DIR := $(USERMOD_DIR)

# The engine is the repository's cli/
OPENLIBCLI_ENGINE_DIR := $(OPENLIBCLI_MOD_DIR)/../../../../../cli

SRC_USERMOD_C += $(OPENLIBCLI_MOD_DIR)/modopenlibcli.c

# MicroPython names a module's objects after the source's path inside USER_C_MODULES, which
# the engine is not in: its sources are named by file and found through vpath, so their
# objects stay in the build folder.
SRC_USERMOD_C += cli.c cli_args_parse.c
vpath cli.c $(OPENLIBCLI_ENGINE_DIR)
vpath cli_args_parse.c $(OPENLIBCLI_ENGINE_DIR)/utils

CFLAGS_USERMOD += -I$(OPENLIBCLI_ENGINE_DIR)
CFLAGS_USERMOD += -I$(OPENLIBCLI_ENGINE_DIR)/config
CFLAGS_USERMOD += -I$(OPENLIBCLI_ENGINE_DIR)/utils
