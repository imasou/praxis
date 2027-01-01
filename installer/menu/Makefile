# SPDX-License-Identifier: GPL-3.0-or-later
#
# The menu of the installer: one static program.  musl keeps it small, and its
# crypt() needs no other library.

CC = musl-gcc
CFLAGS = -O2 -Wall -Wextra -Wno-missing-field-initializers
SOURCES = menu.c screens.c answers.c machine.c sexp.c fuzzy.c tui.c util.c

menu: $(SOURCES) menu.h
	$(CC) -std=gnu11 -D_GNU_SOURCE $(CFLAGS) -static -s -o $@ $(SOURCES)

clean:
	rm -f menu

.PHONY: clean
