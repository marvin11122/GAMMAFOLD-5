# GammaFold 5 — native build

CC      ?= gcc
NASM    ?= nasm
LEAN    ?= $(shell command -v lean 2>/dev/null || echo $(HOME)/.elan/bin/lean)
SBCL    ?= sbcl
CFLAGS  ?= -O2
CFLAGS  += -std=c11 -Wall -Wextra -Werror -fPIC -I c

BUILD   := build
LIB     := $(BUILD)/libgammafold.so
BIN     := $(BUILD)/gammafold5

.PHONY: all asm lib cli lean test llm-smoke hero clean

all: $(BIN)

asm: $(BUILD)/mix64.o

$(BUILD):
	mkdir -p $(BUILD)

$(BUILD)/mix64.o: asm/mix64.asm | $(BUILD)
	$(NASM) -f elf64 -o $@ $<

$(BUILD)/team_ai.o: c/team_ai.c c/team_ai.h | $(BUILD)
	$(CC) $(CFLAGS) -c -o $@ c/team_ai.c

$(BUILD)/gf5_cli.o: c/gf5_cli.c c/team_ai.h | $(BUILD)
	$(CC) $(CFLAGS) -c -o $@ c/gf5_cli.c

$(BUILD)/gf5_http.o: c/gf5_http.c c/team_ai.h | $(BUILD)
	$(CC) $(CFLAGS) -c -o $@ c/gf5_http.c

lib: $(LIB)

$(LIB): $(BUILD)/team_ai.o $(BUILD)/mix64.o $(BUILD)/gf5_http.o
	$(CC) -shared -Wl,-soname,libgammafold.so -Wl,--no-undefined -o $@ $^

cli: $(BIN)

$(BIN): $(BUILD)/gf5_cli.o $(LIB)
	$(CC) -o $@ $(BUILD)/gf5_cli.o -L$(BUILD) -lgammafold -Wl,-rpath,'$$ORIGIN'

lean:
	$(LEAN) lean/TeamAI.lean

test: all lean
	./tests/run_tests.sh

llm-smoke: all
	./scripts/llm_smoke.sh

hero:
	python3 scripts/render_hero.py

clean:
	rm -f $(BUILD)/*
