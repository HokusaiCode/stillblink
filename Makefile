CC ?= cc
CFLAGS ?= -O2
WARN = -std=c11 -Wall -Wextra

# Static, so it still runs when the system libraries do not.
stillblink: stillblink.c
	$(CC) $(WARN) $(CFLAGS) -static -o $@ $< -lm

PREFIX ?= /usr/local

install: stillblink
	install -Dm755 stillblink $(DESTDIR)$(PREFIX)/bin/stillblink

uninstall:
	rm -f $(DESTDIR)$(PREFIX)/bin/stillblink

debug: stillblink.c
	$(CC) $(WARN) -g -O1 -fsanitize=address,undefined -o stillblink-debug $< -lm

# Starts one bar short of four lines; used by test/clear.py.
clear: stillblink.c
	$(CC) $(WARN) $(CFLAGS) -DTEST_CLEAR -o stillblink-clear $< -lm

clean:
	rm -f stillblink stillblink-debug stillblink-clear

.PHONY: install uninstall debug clear clean
