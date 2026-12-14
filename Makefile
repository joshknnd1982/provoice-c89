# ProVoice re-implementation - portable C89
CC      ?= cc
CFLAGS  ?= -O2
CFLAGS  += -std=c89 -pedantic -Wall -Wextra
AR      ?= ar

SRC = src/pv_api.c src/pv_text.c src/pv_synth.c src/pv_dict.c \
      src/pv_spch_data.c src/pv_ngn_data.c src/pv_voice_data.c src/pv_dict_data.c
OBJ = $(SRC:.c=.o)

all: libprovoice.a pvsay check_vectors

libprovoice.a: $(OBJ)
	$(AR) rcs $@ $(OBJ)

src/%.o: src/%.c src/pv_internal.h src/pv_tables.h include/provoice.h
	$(CC) $(CFLAGS) -Iinclude -Isrc -c $< -o $@

pvsay: examples/pvsay.c libprovoice.a
	$(CC) $(CFLAGS) -Iinclude -o $@ examples/pvsay.c libprovoice.a

check_vectors: tests/check_vectors.c libprovoice.a
	$(CC) $(CFLAGS) -Iinclude -o $@ tests/check_vectors.c libprovoice.a

test: check_vectors
	./check_vectors tests/vectors.txt

# Regenerate the built-in data from the original files (normally not needed):
#   make embed ORIG=/path/to/monologue
embed:
	python3 tools/embed_data.py $(ORIG)/FB_11K8.DLL $(ORIG)/FB_DEFLT.DIC src

# ---- verification against the original binaries (see verify/README.md) ----
# Win16 emulator used as the reference ("oracle"); runs the original binaries
oracle: verify/cpu.c verify/win16.c verify/main.c
	$(CC) -O2 -o $@ verify/cpu.c verify/win16.c verify/main.c

pvphon: verify/pvphon.c libprovoice.a
	$(CC) $(CFLAGS) -Iinclude -o $@ verify/pvphon.c libprovoice.a

pvsay_raw: verify/pvsay_raw.c libprovoice.a
	$(CC) $(CFLAGS) -Iinclude -o $@ verify/pvsay_raw.c libprovoice.a

verify-tools: oracle pvphon pvsay_raw

clean:
	rm -f $(OBJ) libprovoice.a pvsay check_vectors oracle pvphon pvsay_raw

.PHONY: all test clean verify-tools embed
