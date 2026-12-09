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
	SbRect rect;      /* panel rect DATA ONLY */
	int rectvalid;
} sb;

static int readproc(const char *path, char *buf, size_t sz);

/* read /proc/<pid>/comm into buf (newline stripped); returns 1 on success */
static int
readcomm(int pid, char *buf, size_t sz)
{
	char path[64];

	snprintf(path, sizeof(path), "/proc/%d/comm", pid);
	if (readproc(path, buf, sz) <= 0)
		return 0;
	buf[strcspn(buf, "\n")] = '\0';
	return 1;
}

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
	char buf[128];

	sb.n = 0;

	/* workspaces */
	if (ws)
		sb_add('w', ws->id, SB_ACT_WS,
			ws->name ? ws->name : "workspace",
			ws->project ? ws->project : "active");

	/* projects */
	if (ws && ws->project) {
		const char *base = strrchr(ws->project, '/');
		base = base ? base + 1 : ws->project;
		sb_add('p', ws->id, SB_ACT_WS, base, ws->project);
	}

	/* tabs */
	if (tab)
		sb_add('t', wmactivewsp() ? wmactivewsp()->ctab : 0, SB_ACT_TAB,
			tab->name ? tab->name : "tab",
			pane && pane->title ? pane->title : "");

	/* session status */
	if (pane) {
		char *cwd = getcwd_by_pid(pane->pid);
		snprintf(buf, sizeof(buf), "pid %d  panes %d  %s",
			(int)pane->pid, wmleafcount(), cwd ? cwd : "?");
		free(cwd);
		sb_add('u', -1, SB_ACT_NONE,
			pane->title ? pane->title : "session", buf);
	}

	/* processes + AI sessions (shared bounded scan) */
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
		if (pgid > 0)
			readcomm((int)pgid, comm, sizeof(comm));
		if (!comm[0]) {
			readcomm((int)p->pid, comm, sizeof(comm));
			snprintf(buf, sizeof(buf), "pane %d shell", i);
		} else {
			snprintf(buf, sizeof(buf), "pane %d", i);
		}
		sb_add('r', i, SB_ACT_PANE, comm[0] ? comm : "shell", buf);
	}

	sb_ai_sessions();
}

int
sb_show(void)
{
	if (sb.vis)
		return WM_OVL_OK;
	if (wmoverlaycheck(WM_OVL_SIDEBAR, WM_OVL_OP_SHOW) != WM_OVL_OK)
		return WM_OVL_BUSY;
	if (!sb.cap) {
		int cap = sb_maxitems > 0 ? sb_maxitems : SB_MAXITEMS;
		sb.items = calloc(cap, sizeof(SItem));
		if (!sb.items)
			return WM_OVL_FAIL;
		sb.cap = cap;
	}
	sbuild();
	sb.sel = 0;
	{
		/* start on the row for the active pane, if present */
		int i, idx = wmpaneofpid((int)wmactivepane()->pid);
		for (i = 0; i < sb.n; i++)
			if (sb.items[i].kind == 'r' && sb.items[i].id == idx) {
				sb.sel = i;
				break;
			}
	}
	sb.top = 0;
	sb.vis = 1;
	sb.rectvalid = 0;
	tfulldirt();
	redraw();
	return WM_OVL_OK;
}

int
sb_hide(void)
{
	if (!sb.vis)
		return wmoverlaycheck(WM_OVL_SIDEBAR, WM_OVL_OP_HIDE);
	sb.vis = 0;
	free(sb.items);
	sb.items = NULL;
	sb.n = 0;
	sb.cap = 0;
	sb.rectvalid = 0;
	tfulldirt();
	redraw();
	return WM_OVL_OK;
}

int
sb_toggle(void)
{
	if (sb.vis)
		return sb_hide();
	return sb_show();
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
sb_setpanel(SbRect *r)
{
	sb.rect = *r;
	sb.shown = r->rows;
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
	int idx;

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
		/* 'r' rows store a pane index; 's' rows store a pid */
		if (it->kind == 's') {
			idx = wmpaneofpid(it->id);
			if (idx >= 0)
				wmpaneactivate(idx);
		} else {
			wmpaneactivate(it->id);
		}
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
		int max = sb.n - sb.shown;
		if (max < 0) max = 0;
		if (sb.sel < sb.top)
			sb.top = sb.sel;
		else if (sb.sel >= sb.top + sb.shown)
			sb.top = sb.sel - sb.shown + 1;
		if (sb.top < 0) sb.top = 0;
		if (sb.top > max) sb.top = max;
	}
	redraw();
}

int
sb_key(XKeyEvent *e)
{
	KeySym ksym;

	ksym = XLookupKeysym(e, (e->state & ShiftMask) ? 1 : 0);

	if (!sb.vis) {
		if (sb_entrykey && ksym == (KeySym)sb_entrykey &&
		    modmatch(sb_entry, e->state)) {
			sb_show();
			return 1;
		}
		return 0;
	}

	/* visible: this is an explicit interaction mode; consume every key so
	 * nothing leaks to the shell/TUI. Navigation is acted on, the rest
	 * ignored. */
	if (wmmodeget() != WM_OFF)
		return 0;
	switch (ksym) {
	case XK_Escape:
		sb_hide();
		break;
	case XK_Return:
		sb_activate();
		sb_hide();
		break;
	case XK_Tab:
	case XK_Down:
	case 'j':
		sbmove(1);
		break;
	case XK_ISO_Left_Tab:
	case XK_Up:
	case 'k':
		sbmove(-1);
		break;
	}
	return 1;
}

int
sb_click(int button, int x, int y)
{
	int cx, cy, row, max;

	if (!sb.vis)
		return 0;

	max = sb.n - sb.shown;
	if (max < 0) max = 0;
	if (button == Button4) {
		if (sb.top > 0) { sb.top--; redraw(); }
		return 1;
	}
	if (button == Button5) {
		if (sb.top < max) { sb.top++; redraw(); }
		return 1;
	}

	cx = x;
	cy = y;
	if (!sb.rectvalid ||
	    cx < sb.rect.px || cx >= sb.rect.px + sb.rect.pw ||
	    cy < sb.rect.py || cy >= sb.rect.py + sb.rect.ph) {
		sb_hide();
		return 1;
	}

	if (cy < sb.rect.row0y)
		return 1;

	row = sb.top + (cy - sb.rect.row0y) / (sb.rect.rowh ? sb.rect.rowh : 1);
	if (row < 0 || row >= sb.n || row >= sb.top + sb.shown)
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

/* session status from process state: R=running, S/D/T=waiting, Z/X=completed */
static const char *
procstatus(int pid)
{
	char path[64], buf[128];
	int fd, r;
	char *rp, state = '?';

	snprintf(path, sizeof(path), "/proc/%d/stat", pid);
	if ((fd = open(path, O_RDONLY)) < 0)
		return "completed";
	r = read(fd, buf, sizeof(buf) - 1);
	close(fd);
	if (r <= 0)
		return "completed";
	buf[r] = '\0';
	/* state is the field after the ')' that closes comm */
	if ((rp = strrchr(buf, ')')) != NULL && rp[1] == ' ')
		state = rp[2];
	switch (state) {
	case 'R': return "running";
	case 'S':
	case 'D':
	case 'T':
	case 't': return "waiting";
	case 'Z':
	case 'X': return "completed";
	default:  return "running";
	}
}

/*
 * Resolve pid to an AI harness name. comm-only when lite is set; otherwise
 * also try the cmdline argv[0] basename. Returns 1 and fills name on match.
 */
static int
aiprocname(int pid, int lite, char *name, size_t sz)
{
	char path[64], buf[256], base[64];
	char *slash;

	if (!readcomm(pid, base, sizeof(base)))
		return 0;

	if (!isaiproc(base)) {
		if (lite)
			return 0;
		snprintf(path, sizeof(path), "/proc/%d/cmdline", pid);
		if (readproc(path, buf, sizeof(buf)) <= 0 || !buf[0])
			return 0;
		slash = strrchr(buf, '/');
		snprintf(base, sizeof(base), "%s", slash ? slash + 1 : buf);
		if (!isaiproc(base))
			return 0;
	}
	snprintf(name, sz, "%s", base);
	return 1;
}

static int
already_ai(SbAiSession *out, int n, int pid)
{
	int i;

	for (i = 0; i < n; i++)
		if (out[i].pid == pid)
			return 1;
	return 0;
}

/* collect descendants of pid into out[] (bounded), returns count */
static int
descendants(int pid, int *out, int cap)
{
	int n = 0, i;
	char path[64], buf[512];
	char *tok, *save = NULL;

	snprintf(path, sizeof(path), "/proc/%d/task/%d/children", pid, pid);
	if (readproc(path, buf, sizeof(buf)) <= 0)
		return 0;
	for (tok = strtok_r(buf, " \n", &save); tok && n < cap;
	     tok = strtok_r(NULL, " \n", &save)) {
		int c = atoi(tok);
		if (c <= 0)
			continue;
		out[n++] = c;
		/* recurse but the cap bounds total work */
		i = descendants(c, out + n, cap - n);
		n += i;
	}
	return n;
}

/*
 * Scan for running AI harnesses into out[] (bounded, deduped by pid). This is
 * the single detector shared by the sidebar and the palette. All profiles show
 * this category; Lite caps cost by walking only descendants of st's panes and
 * matching comm only. Balanced/Performance scan all of /proc under a time
 * budget so a slow /proc degrades instead of stalling the caller.
 */
int
sb_ai_collect(SbAiSession *out, int cap)
{
	struct timespec t0, now;
	char name[64];
	WmNode *lv[64];
	int lite, n = 0, np, i;

	if (!out || cap <= 0)
		return 0;
	lite = wmislite();
	clock_gettime(CLOCK_MONOTONIC, &t0);

	if (lite) {
		int kids[256], nk;
		np = wmleaves(lv, 64);
		for (i = 0; i < np && n < cap; i++) {
			int j;
			if (!lv[i]->pane)
				continue;
			nk = descendants((int)lv[i]->pane->pid, kids, 256);
			for (j = 0; j < nk && n < cap; j++) {
				clock_gettime(CLOCK_MONOTONIC, &now);
				if (TIMEDIFF(now, t0) > 3)
					return n;
				if (!aiprocname(kids[j], 1, name, sizeof(name)))
					continue;
				if (already_ai(out, n, kids[j]))
					continue;
				out[n].pid = kids[j];
				snprintf(out[n].name, sizeof(out[n].name), "%s",
					name);
				snprintf(out[n].status, sizeof(out[n].status),
					"%s", procstatus(kids[j]));
				n++;
			}
		}
		return n;
	}

	{
		DIR *d;
		struct dirent *de;
		int mypid = (int)getpid();

		if (!(d = opendir("/proc")))
			return 0;
		while ((de = readdir(d)) != NULL && n < cap) {
			int pid;
			if (de->d_name[0] < '0' || de->d_name[0] > '9')
				continue;
			pid = atoi(de->d_name);
			if (pid <= 0 || pid == mypid)
				continue;
			clock_gettime(CLOCK_MONOTONIC, &now);
			if (TIMEDIFF(now, t0) > 3)
				break;
			if (!aiprocname(pid, 0, name, sizeof(name)))
				continue;
			if (already_ai(out, n, pid))
				continue;
			out[n].pid = pid;
			snprintf(out[n].name, sizeof(out[n].name), "%s", name);
			snprintf(out[n].status, sizeof(out[n].status), "%s",
				procstatus(pid));
			n++;
		}
		closedir(d);
	}
	return n;
}

/* append detected AI sessions as sidebar rows */
int
sb_ai_sessions(void)
{
	SbAiSession sess[SB_AI_MAX];
	int n, i, added = 0;

	n = sb_ai_collect(sess, SB_AI_MAX);
	for (i = 0; i < n && sb.n < sb.cap; i++, added++)
		sb_add('s', sess[i].pid, SB_ACT_PANE,
			sess[i].name, sess[i].status);
	return added;
}
