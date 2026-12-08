/* See LICENSE for license details. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dirent.h>
#include <fcntl.h>
#include <time.h>
#include <unistd.h>

#include "sidebar.h"
#include "wm.h"

static struct {
	int vis;          /* 0 hidden (rest state) */
	int sel;          /* selected actionable item index */
	int n, cap;
	SItem *items;     /* NULL when hidden */
	int top;          /* scroll offset */
	int shown;        /* rows actually visible (published by x.c) */
	int px, py, pw, ph, row0y, rowh;  /* panel rect DATA ONLY */
	int rectvalid;
} sb;

static int readproc(const char *path, char *buf, size_t sz);

static SItem *
sb_add(char kind, int id, int action, const char *label, const char *sublabel)
{
	SItem *it;

	if (sb.n >= sb.cap)
		return NULL;
	it = &sb.items[sb.n++];
	it->kind = kind;
	it->id = id;
	it->action = action;
	snprintf(it->label, sizeof(it->label), "%s", label ? label : "");
	snprintf(it->sublabel, sizeof(it->sublabel), "%s", sublabel ? sublabel : "");
	return it;
}

/* fill items from live wm state; called once per show */
static void
sbuild(void)
{
	WmWs *ws = wmactivewsp();
	WmTab *tab = wmactivetabp();
	WmPane *pane = wmactivepane();
	WmNode *lv[64];
	int i, n;
	char buf[64];

	sb.n = 0;

	/* workspaces */
	if (ws)
		sb_add('w', ws->id, SB_ACT_WS,
			ws->name ? ws->name : "workspace",
			ws->project ? ws->project : "active");

	/* projects */
	if (ws && ws->project)
		sb_add('p', ws->id, SB_ACT_WS, "project", ws->project);

	/* tabs */
	if (tab)
		sb_add('t', tab->id, SB_ACT_TAB,
			tab->name ? tab->name : "tab",
			pane && pane->title ? pane->title : "");

	/* session status */
	if (pane) {
		snprintf(buf, sizeof(buf), "pid %d", (int)pane->pid);
		sb_add('u', -1, SB_ACT_NONE,
			pane->title ? pane->title : "session", buf);
	}

	/* processes: one row per pane, showing the foreground job */
	n = wmleaves(lv, 64);
	for (i = 0; i < n; i++) {
		WmPane *p = lv[i]->pane;
		char comm[64] = "";
		pid_t pgid;

		if (!p)
			continue;
		if (p->exited) {
			snprintf(buf, sizeof(buf), "pane %d (exited)", i);
			sb_add('r', i, SB_ACT_PANE, "exited", buf);
			continue;
		}
		pgid = p->cmdfd >= 0 ? tcgetpgrp(p->cmdfd) : -1;
		if (pgid > 0) {
			char path[64];
			snprintf(path, sizeof(path), "/proc/%d/comm", (int)pgid);
			if (readproc(path, comm, sizeof(comm)) <= 0)
				comm[0] = '\0';
			comm[strcspn(comm, "\n")] = '\0';
		}
		if (!comm[0]) {
			/* no foreground pgrp: fall back to the shell */
			char path[64];
			snprintf(path, sizeof(path), "/proc/%d/comm", (int)p->pid);
			if (readproc(path, comm, sizeof(comm)) > 0)
				comm[strcspn(comm, "\n")] = '\0';
			snprintf(buf, sizeof(buf), "pane %d shell", i);
		} else {
			snprintf(buf, sizeof(buf), "pane %d", i);
		}
		sb_add('r', i, SB_ACT_PANE, comm[0] ? comm : "shell", buf);
	}

	/* AI sessions (bounded /proc scan) */
	sb_ai_sessions();
}

void
sb_show(void)
{
	if (sb.vis)
		return;
	if (!sb.cap) {
		sb.items = calloc(SB_MAXITEMS, sizeof(SItem));
		if (!sb.items)
			return;
		sb.cap = SB_MAXITEMS;
	}
	sbuild();
	sb.sel = 0;
	sb.top = 0;
	sb.vis = 1;
	sb.rectvalid = 0;
	tfulldirt();
	redraw();
}

void
sb_hide(void)
{
	sb.vis = 0;
	free(sb.items);
	sb.items = NULL;
	sb.n = 0;
	sb.cap = 0;
	sb.rectvalid = 0;
	tfulldirt();
	redraw();
}

void
sb_toggle(void)
{
	if (sb.vis)
		sb_hide();
	else
		sb_show();
}

int
sb_visible(void)
{
	return sb.vis;
}

const SItem *
sb_items(int *n, int *sel, int *top)
{
	*n = sb.n;
	*sel = sb.sel;
	*top = sb.top;
	return sb.items;
}

void
sb_setpanel(int px, int py, int pw, int ph, int row0y, int rowh, int rows)
{
	sb.px = px; sb.py = py; sb.pw = pw; sb.ph = ph;
	sb.row0y = row0y; sb.rowh = rowh; sb.shown = rows;
	sb.rectvalid = 1;
}

/* match a modifier mask against state, honoring ignoremod (same as x.c) */
static int
modmatch(unsigned int mask, unsigned int state)
{
	if (mask == 0xffffffffu) /* XK_ANY_MOD */
		return 1;
	return mask == (state & ~xignoremod());
}

/* dispatch the selected item */
static void
sb_activate(void)
{
	SItem *it;

	if (sb.sel < 0 || sb.sel >= sb.n)
		return;
	it = &sb.items[sb.sel];
	switch (it->action) {
	case SB_ACT_WS:
		wmwsactivate(it->id);
		break;
	case SB_ACT_TAB:
		if (wmactivewsp())
			wmtabactivate(wmactivewsp()->id, it->id);
		break;
	case SB_ACT_PANE:
		wmpaneactivate(it->id);
		break;
	default:
		break;
	}
}

/* move selection to the next actionable item in direction d */
static void
sbmove(int d)
{
	int i = sb.sel;

	if (sb.n == 0)
		return;
	do {
		i += d;
		if (i < 0) i = sb.n - 1;
		if (i >= sb.n) i = 0;
	} while (i != sb.sel && sb.items[i].action == SB_ACT_NONE);
	sb.sel = i;
	/* scroll into view */
	if (sb.shown > 0) {
		if (sb.sel < sb.top)
			sb.top = sb.sel;
		else if (sb.sel >= sb.top + sb.shown)
			sb.top = sb.sel - sb.shown + 1;
		if (sb.top < 0)
			sb.top = 0;
	}
}

int
sb_key(XKeyEvent *e)
{
	KeySym ksym;
	extern unsigned int sb_entry;
	extern unsigned long sb_entrykey;

	ksym = XLookupKeysym(e, (e->state & ShiftMask) ? 1 : 0);

	if (!sb.vis) {
		if (sb_entrykey && ksym == (KeySym)sb_entrykey &&
		    modmatch(sb_entry, e->state)) {
			sb_show();
			return 1;
		}
		return 0;
	}

	/* visible: own navigation keys, pass everything else to the shell */
	if (wmmodeget() != WM_OFF)
		return 0;
	switch (ksym) {
	case XK_Escape:
		sb_hide();
		return 1;
	case XK_Return:
		sb_activate();
		sb_hide();
		return 1;
	case XK_Tab:
	case XK_Down:
		sbmove(1);
		return 1;
	case XK_ISO_Left_Tab:
	case XK_Up:
		sbmove(-1);
		return 1;
	case 'j':
		sbmove(1);
		return 1;
	case 'k':
		sbmove(-1);
		return 1;
	}
	return 0;
}

int
sb_click(XButtonEvent *e)
{
	int cx, cy, row;

	if (!sb.vis)
		return 0;

	if (e->button == Button4) {
		if (sb.top > 0)
			sb.top--;
		return 1;
	}
	if (e->button == Button5) {
		if (sb.top < sb.n - 1)
			sb.top++;
		return 1;
	}

	cx = e->x;
	cy = e->y;
	if (!sb.rectvalid ||
	    cx < sb.px || cx >= sb.px + sb.pw ||
	    cy < sb.py || cy >= sb.py + sb.ph) {
		sb_hide();
		return 1;
	}

	if (cy < sb.row0y)
		return 1;

	row = sb.top + (cy - sb.row0y) / (sb.rowh ? sb.rowh : 1);
	if (row < 0 || row >= sb.n)
		return 1;

	if (sb.items[row].action != SB_ACT_NONE) {
		sb.sel = row;
		sb_activate();
	}
	sb_hide();
	return 1;
}

/* basename match of an AI process name against aicprocs[] */
static int
isaiproc(const char *name)
{
	int i;

	if (!name || !*name)
		return 0;
	for (i = 0; i < aicproccount; i++)
		if (!strcmp(name, aicprocs[i]))
			return 1;
	return 0;
}

/* read a small /proc file into buf, return length or -1 */
static int
readproc(const char *path, char *buf, size_t sz)
{
	int fd, n;

	if ((fd = open(path, O_RDONLY)) < 0)
		return -1;
	n = read(fd, buf, sz - 1);
	close(fd);
	if (n < 0)
		return -1;
	buf[n] = '\0';
	return n;
}

/*
 * Scan /proc for running AI harnesses (exact basename/comm match against
 * aicprocs[]) and append kind-'s' items. Returns the number added.
 */
int
sb_ai_sessions(void)
{
	DIR *d;
	struct dirent *de;
	char path[64], buf[256], base[64];
	int added = 0, mypid = (int)getpid();
	struct timespec t0, now;

	clock_gettime(CLOCK_MONOTONIC, &t0);
	if (!(d = opendir("/proc")))
		return 0;

	while ((de = readdir(d)) != NULL) {
		char *slash;
		int pid;

		if (de->d_name[0] < '0' || de->d_name[0] > '9')
			continue;
		pid = atoi(de->d_name);
		if (pid <= 0 || pid == mypid)
			continue;

		/* budget gate: stop scanning if we've spent too long */
		clock_gettime(CLOCK_MONOTONIC, &now);
		if (TIMEDIFF(now, t0) > 3)
			break;

		snprintf(path, sizeof(path), "/proc/%d/comm", pid);
		if (readproc(path, buf, sizeof(buf)) <= 0)
			continue;
		buf[strcspn(buf, "\n")] = '\0';
		snprintf(base, sizeof(base), "%s", buf);

		if (!isaiproc(base)) {
			/* fall back to argv[0] basename from cmdline */
			snprintf(path, sizeof(path), "/proc/%d/cmdline", pid);
			if (readproc(path, buf, sizeof(buf)) <= 0)
				continue;
			if (!buf[0])
				continue;
			slash = strrchr(buf, '/');
			snprintf(base, sizeof(base), "%s", slash ? slash + 1 : buf);
			if (!isaiproc(base))
				continue;
		}

		if (sb.n >= sb.cap)
			break; /* matched items capped */
		sb_add('s', pid, SB_ACT_PANE, base, "running");
		added++;
	}
	closedir(d);
	return added;
}
