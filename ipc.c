/* See LICENSE for license details. */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>

#include "st.h"
#include "wm.h"
#include "ipc.h"

static int listenfd = -1;
static char sockpath[108];

int
ipcstart(void)
{
	struct sockaddr_un addr;
	const char *dir = getenv("XDG_RUNTIME_DIR");
	char base[96];

	if (listenfd >= 0)
		return listenfd;

	if (dir && *dir)
		snprintf(base, sizeof(base), "%s/st", dir);
	else
		snprintf(base, sizeof(base), "/tmp/st-%d", (int)getuid());
	mkdir(base, 0700);
	snprintf(sockpath, sizeof(sockpath), "%s/%d.sock", base, (int)getpid());

	if (strlen(sockpath) >= sizeof(addr.sun_path))
		return -1;

	if ((listenfd = socket(AF_UNIX, SOCK_STREAM, 0)) < 0)
		return -1;
	memset(&addr, 0, sizeof(addr));
	addr.sun_family = AF_UNIX;
	strncpy(addr.sun_path, sockpath, sizeof(addr.sun_path) - 1);
	unlink(sockpath);
	if (bind(listenfd, (struct sockaddr *)&addr, sizeof(addr)) < 0 ||
	    listen(listenfd, 5) < 0) {
		close(listenfd);
		listenfd = -1;
		return -1;
	}
	chmod(sockpath, 0600);
	{
		char latest[108];
		snprintf(latest, sizeof(latest), "%s/latest", base);
		unlink(latest);
		symlink(sockpath, latest);
	}
	return listenfd;
}

void
ipcstop(void)
{
	if (listenfd >= 0) {
		close(listenfd);
		unlink(sockpath);
		listenfd = -1;
	}
}

int
ipcfd(void)
{
	return listenfd;
}

int
ipcserve(int fd)
{
	int cfd;
	char req[1024], resp[2048];
	ssize_t n;
	size_t off = 0, wlen, woff = 0;

	if ((cfd = accept(fd, NULL, NULL)) < 0)
		return 0;

	/* read one line */
	while (off < sizeof(req) - 1) {
		n = read(cfd, req + off, 1);
		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0)
			break;
		if (req[off] == '\n')
			break;
		off++;
	}
	req[off] = '\0';

	wmipccommand(req, resp, sizeof(resp));
	wlen = strlen(resp);
	while (woff < wlen) {
		n = write(cfd, resp + woff, wlen - woff);
		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0)
			break;
		woff += n;
	}
	close(cfd);
	return 1;
}
