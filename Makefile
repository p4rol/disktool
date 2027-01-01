# Copyright (c) 2026 p4rol
#
# Permission to use, copy, modify, and distribute this software for any
# purpose with or without fee is hereby granted, provided that the above
# copyright notice and this permission notice appear in all copies.
#
# THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
# WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
# MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
# ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
# WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN
# ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF
# OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
#
# disktool: OpenBSD only. Works with BSD make.

PROG=		disktool
PREFIX?=	/usr/local
BINDIR?=	$(PREFIX)/sbin
MANDIR?=	$(PREFIX)/man
FISHDIR?=	$(PREFIX)/share/fish/vendor_completions.d

CC?=		cc
CFLAGS?=	-O2 -g
WARNFLAGS=	-std=c99 -Wall -Wextra -Wpedantic -Wshadow -Wpointer-arith \
		-Wcast-qual -Wstrict-prototypes -Wmissing-prototypes \
		-Wformat=2 -Werror
ALL_CFLAGS=	$(WARNFLAGS) $(CFLAGS) -Isrc

LIBSRCS=	src/auto.c src/exec.c src/find.c src/fsinfo.c src/gpt.c src/io.c \
		src/label.c src/mbr.c src/model.c src/move.c src/ops.c \
		src/progress.c \
		src/show.c src/softraid.c src/use.c src/util.c src/view.c \
		src/watch.c src/write.c
SRCS=		src/main.c src/tui.c $(LIBSRCS)
HDRS=		src/disktool.h

all: $(PROG)

$(PROG): $(SRCS) $(HDRS)
	$(CC) $(ALL_CFLAGS) $(LDFLAGS) -o $@ $(SRCS) -lcurses -lutil

# The test build: writes only to the disks in DISKTOOL_TEST_DISKS, never
# to the disk of /, and takes its backup folder and fstab from the
# environment (DISKTOOL_BACKUPS, DISKTOOL_FSTAB).
disktool-test: $(SRCS) $(HDRS)
	$(CC) $(ALL_CFLAGS) -DDT_TEST $(LDFLAGS) -o $@ $(SRCS) -lcurses -lutil

tests/mkimg: tests/mkimg.c src/util.c $(HDRS)
	$(CC) $(ALL_CFLAGS) -o $@ tests/mkimg.c src/util.c

# With the stops of the test build: the crash tests of a move, in a file.
tests/test_unit: tests/test_unit.c $(LIBSRCS) $(HDRS)
	$(CC) $(ALL_CFLAGS) -DDT_TEST -o $@ tests/test_unit.c $(LIBSRCS) -lutil

# Needs no root and writes no disk: unit tests, images, golden output of
# show, of apply -n and of the screen (in tmux), the pictures of the
# screen, the fish completions and the documents.
test: $(PROG) tests/mkimg tests/test_unit
	./tests/test_unit
	sh tests/test_show.sh
	sh tests/test_ops.sh
	sh tests/test_progress.sh
	sh tests/test_tui.sh
	sh tests/test_screenshots.sh
	sh tests/test_fish.sh
	sh tests/test_docs.sh
	sh tests/test_licence.sh

# Writes the golden output again from the current build; check the diff.
golden: $(PROG) tests/mkimg
	sh tests/test_show.sh -g
	sh tests/test_ops.sh -g
	sh tests/test_tui.sh -g

# Draws the pictures of the screen in docs/screenshots again; look at them
# before a commit.
screenshots: $(PROG) tests/mkimg
	sh tools/screenshots.sh

# Root, vnd(4) and the base tools: run it in the test VM only.
test-root: $(PROG) disktool-test tests/mkimg
	sh tests/root/test_backends.sh
	sh tests/root/test_apply.sh
	sh tests/root/test_resize.sh
	sh tests/root/test_fat.sh
	sh tests/root/test_move.sh
	sh tests/root/test_crash.sh
	sh tests/root/test_random.sh
	sh tests/root/test_auto.sh
	sh tests/root/test_newdisk.sh
	sh tests/root/test_softraid.sh
	sh tests/root/test_relabel.sh
	sh tests/root/test_duid.sh
	sh tests/root/test_mount.sh
	sh tests/root/test_hotplug.sh
	sh tests/root/test_uuid.sh
	sh tests/root/test_find.sh
	sh tests/root/test_area.sh
	sh tests/root/test_logical.sh

install: $(PROG)
	install -d $(DESTDIR)$(BINDIR) $(DESTDIR)$(MANDIR)/man8 \
	    $(DESTDIR)$(FISHDIR)
	install -m 555 $(PROG) $(DESTDIR)$(BINDIR)/$(PROG)
	install -m 444 disktool.8 $(DESTDIR)$(MANDIR)/man8/disktool.8
	install -m 444 disktool.fish $(DESTDIR)$(FISHDIR)/disktool.fish

clean:
	rm -f $(PROG) disktool-test tests/mkimg tests/test_unit

.PHONY: all test golden screenshots test-root install clean
