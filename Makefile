# make linux = the same program for a PC (talks to a ps5debug server at EMMA_HOST:EMMA_PORT)
# ./build.sh  = the PS5 payload
CC     ?= gcc
WARN    = -std=c99 -Wall -Wextra -Werror -ffp-contract=off -D_GNU_SOURCE
CFLAGS ?= -O2 -g
SRC     = $(addprefix src/,main.c ps5dbg.c voice.c reads.c log.c mapgen.c) $(wildcard navcore/*.c)
# sha256 of the navgraph.bin that src/mapgen.c must produce
GRAPH_SHA ?= a792e7a4b323e915bc893dcf5300ebc5e7433e167e8679681393b311a82dc5e6
PACK_INDEX_SHA ?= df7f23b4a5b0527cfb480f895f4557e384e084925937c7037fce6646acd5cbbb

linux: out/emma-linux
embed: out/embed.h

out/embed.h: embed.py cave/stage5.bin cave/stage7d.bin rows7d.bin Makefile
	mkdir -p out
	python3 -I embed.py $(GRAPH_SHA) $(PACK_INDEX_SHA) > $@.tmp
	mv $@.tmp $@

out/emma-linux: $(SRC) src/plat_linux.c $(wildcard src/*.h) out/embed.h
	$(CC) $(WARN) $(CFLAGS) -Iout -Isrc -Inavcore -o $@ $(SRC) src/plat_linux.c -lm

clean:
	rm -rf out
.PHONY: linux embed clean
