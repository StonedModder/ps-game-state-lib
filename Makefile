PROJECT := ps-game-state-lib
VERSION ?= 0.1
PS5_HOST ?= ps5
PS5_PORT ?= 9021

ifdef PS5_PAYLOAD_SDK
  include $(PS5_PAYLOAD_SDK)/toolchain/prospero.mk
else
  $(error PS5_PAYLOAD_SDK is undefined)
endif

ELF := ps_game_state_lib.elf
LIB := libps_game_state.a
DIST_DIR := dist
DIST_ELF := $(DIST_DIR)/$(PROJECT)-v$(VERSION).elf
DIST_SUMS := $(DIST_DIR)/SHA256SUMS.txt

CFLAGS := -Wall -Werror -O2 -g -Iinclude
LIB_SRCS := src/fg_state.c src/server.c
LIB_OBJS := $(LIB_SRCS:.c=.o)
PAYLOAD_OBJ := payload/main.o

all: $(ELF) $(LIB)

$(LIB): src/fg_state.o
	$(AR) rcs $@ $^

$(ELF): $(LIB_OBJS) $(PAYLOAD_OBJ)
	$(CC) $(CFLAGS) -o $@ $^ -lkernel_sys

%.o: %.c include/fg_state.h
	$(CC) $(CFLAGS) -c -o $@ $<

release: all
	mkdir -p $(DIST_DIR)
	cp $(ELF) $(DIST_ELF)
	sha256sum $(DIST_ELF) > $(DIST_SUMS)

clean:
	rm -f $(LIB_OBJS) $(PAYLOAD_OBJ) $(ELF) $(LIB)

distclean: clean
	rm -rf $(DIST_DIR)

test: $(ELF)
	$(PS5_DEPLOY) -h $(PS5_HOST) -p $(PS5_PORT) $^

.PHONY: all release clean distclean test
