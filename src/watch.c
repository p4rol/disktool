/*
 * Copyright (c) 2026 p4rol
 *
 * Permission to use, copy, modify, and distribute this software for any
 * purpose with or without fee is hereby granted, provided that the above
 * copyright notice and this permission notice appear in all copies.
 *
 * THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
 * WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
 * MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
 * ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
 * WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN
 * ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF
 * OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
 */

/*
 * watch.c: the disks that come and go while the screen runs (plan, Phase
 * 11, D21 and D23). No pledge(2) allows the sysctl(2) hw.disknames (spike
 * H0), so a child that the screen starts before its pledge reads it every
 * few seconds, sees no file, and writes the list to a pipe when it
 * changes. /dev/hotplug is not used: only one process can open it, and
 * hotplugd(8) takes it.
 */

#include <sys/types.h>
#include <sys/sysctl.h>

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "disktool.h"

/*
 * The disks of a hw.disknames list ("sd0:3a7c...,sd1:,cd0:"), with their
 * DUIDs ("" when the disk has none yet). CD, RAM and floppy drives are
 * left out, as at the start. Returns how many are in out[].
 */
int
dt_dnames_parse(const char *list, struct dt_dname *out, int max)
{
	char buf[1024], *p, *one, *colon;
	int n = 0;

	dt_strlcpy(buf, list, sizeof(buf));
	buf[strcspn(buf, "\n")] = '\0';
	for (p = buf; (one = strsep(&p, ",")) != NULL && n < max;) {
		if ((colon = strchr(one, ':')) != NULL)
			*colon++ = '\0';
		if (*one == '\0' || strncmp(one, "cd", 2) == 0 ||
		    strncmp(one, "rd", 2) == 0 || strncmp(one, "fd", 2) == 0)
			continue;
		dt_strlcpy(out[n].name, one, sizeof(out[n].name));
		dt_strlcpy(out[n].duid, colon != NULL ? colon : "",
		    sizeof(out[n].duid));
		n++;
	}
	return n;
}

/* The index of the disk name in l[0..n-1], or -1. */
int
dt_dnames_find(const struct dt_dname *l, int n, const char *name)
{
	int i;

	for (i = 0; i < n; i++)
		if (strcmp(l[i].name, name) == 0)
			return i;
	return -1;
}

/*
 * Starts the watcher: every secs seconds, it reads hw.disknames, and
 * writes it with a newline when it is not what it wrote last. The first
 * list goes at once. Returns the end of the pipe to read, which does not
 * block, or -1. Call it before pledge(2).
 */
int
dt_watch_start(int secs)
{
	int mib[2] = { CTL_HW, HW_DISKNAMES }, fd[2];
	char buf[1024], last[1024] = "";
	struct timespec ts;
	size_t len;

	if (pipe(fd) == -1)
		return -1;
	switch (fork()) {
	case -1:
		close(fd[0]);
		close(fd[1]);
		return -1;
	case 0:
		close(fd[0]);
		signal(SIGINT, SIG_IGN);
		signal(SIGQUIT, SIG_IGN);
		signal(SIGTSTP, SIG_IGN);
		signal(SIGHUP, SIG_IGN);
		signal(SIGPIPE, SIG_IGN);
		if (unveil("/", "") == -1 || unveil(NULL, NULL) == -1)
			_exit(1);
		ts.tv_sec = secs;
		ts.tv_nsec = 0;
		for (;;) {
			len = sizeof(buf) - 2;
			if (sysctl(mib, 2, buf, &len, NULL, 0) == 0) {
				buf[len < sizeof(buf) - 2 ? len : sizeof(buf) -
				    3] = '\0';
				if (strcmp(buf, last) != 0) {
					dt_strlcpy(last, buf, sizeof(last));
					len = strlen(buf);
					buf[len++] = '\n';
					/* The screen is gone: so is the watcher. */
					if (write(fd[1], buf, len) != (ssize_t)len)
						_exit(0);
				}
			}
			while (nanosleep(&ts, NULL) == -1 && errno == EINTR)
				;
		}
	}
	close(fd[1]);
	if (fcntl(fd[0], F_SETFD, FD_CLOEXEC) == -1 ||
	    fcntl(fd[0], F_SETFL, O_NONBLOCK) == -1) {
		close(fd[0]);
		return -1;
	}
	return fd[0];
}

/*
 * Reads what the watcher wrote on fd, which does not block: the last
 * whole line goes in out. A line can come in more than one read (pipes
 * keep only writes of PIPE_BUF bytes whole), so the rest waits in a
 * buffer of its own. Returns 1 with a new list, 0 with none, -1 when the
 * watcher is gone.
 */
int
dt_watch_read(int fd, char *out, size_t size)
{
	static char part[2048];
	static size_t plen;
	char buf[1024], *nl;
	ssize_t k;
	int got = 0;

	for (;;) {
		if ((k = read(fd, buf, sizeof(buf))) == -1) {
			if (errno == EINTR)
				continue;
			if (errno == EAGAIN)
				break;
			return -1;
		}
		if (k == 0)
			return got ? 1 : -1;
		if (plen + (size_t)k >= sizeof(part))
			plen = 0;	/* no newline in 2K: not a list */
		memcpy(part + plen, buf, (size_t)k);
		plen += (size_t)k;
		while ((nl = memchr(part, '\n', plen)) != NULL) {
			*nl = '\0';
			dt_strlcpy(out, part, size);
			got = 1;
			plen -= (size_t)(nl + 1 - part);
			memmove(part, nl + 1, plen);
		}
	}
	return got;
}
