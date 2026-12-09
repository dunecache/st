/* See LICENSE for license details. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/stat.h>

#include "wm.h"
#include "palette.h"
#include "sidebar.h"
#include "win.h"

static WmWs **wss;      /* workspace table */
static int nws, cws;    /* workspace count, current index */
static WmPane *wmpane;   /* active pane */
extern int panegap;     /* [wm] panegap from config.h */
static int wmmode = WM_OFF;
static int wmsel;        /* overlay selection */
static char wmbuf[128];  /* rename buffer */
static int wmbuflen;
static int wmdirty;
static struct timespec wmdirtyts;
static char wmsessname[64] = "default";
static WmPane *wmqtgt[64];   /* quick-switch row -> pane */
static int wmqn;

static void
wmquickset(WmPane **t, int n)
{
	int i;
	for (i = 0; i < n && i < 64; i++)
		wmqtgt[i] = t[i];
	wmqn = n < 64 ? n : 64;
}
static int wmwidth, wmheight;
static int wmcellw = 1, wmcellh = 1;
static int wmnextid = 1;

static void spawnpane(WmPane *p, const char *cwd);
static void wmsettitle(void);
static void relayouttab(WmTab *t);

static WmTab *
curtab(void)
{
	return wmactivewsp()->tabs[wmactivewsp()->ctab];
}

WmPane *
wmactivepane(void)
{
	return wmpane;
}

WmTab *
wmactivetabp(void)
{
	return curtab();
}

WmWs *
wmactivewsp(void)
{
	return nws ? wss[cws] : NULL;
}

static WmPane *
newpane(void)
{
	WmPane *p;

	if (!(p = calloc(1, sizeof(*p))))
		die("wm: out of memory\n");
	p->cmdfd = -1;
	return p;
}

static WmNode *
newnode(WmPane *p)
{
	WmNode *n;

	if (!(n = calloc(1, sizeof(*n))))
		die("wm: out of memory\n");
	n->pane = p;
	n->ratio = 0.5f;
	if (p)
		p->node = n;
	return n;
}

/* release a pane's terminal screen state (mirrors tnew's reset) */
static void
tfree(WmPane *p)
{
	Term *t;
	int i;

	if (!p)
		return;
	t = &p->term;
	for (i = 0; i < t->row; i++) {
		free(t->line[i]);
		free(t->alt[i]);
	}
	for (i = 0; i < HISTSIZE; i++)
		free(t->hist[i]);
	free(t->line);
	free(t->alt);
	free(t->dirty);
	free(t->tabs);
}

static void
freeleaf(WmNode *n)
{
	if (!n)
		return;
	freeleaf(n->a);
	freeleaf(n->b);
	if (n->pane) {
		tfree(n->pane);
		free(n->pane->title);
		free(n->pane->cwd);
		free(n->pane);
	}
	free(n);
}

/* deepest ancestor of dir containing a .git entry, or NULL */
static char *
gitroot(const char *dir)
{
	char path[PATH_MAX], *slash, found[PATH_MAX] = "";
	struct stat sb;

	if (!dir)
		return NULL;
	snprintf(path, sizeof(path), "%s", dir);
	for (;;) {
		char g[PATH_MAX];
		snprintf(g, sizeof(g), "%s/.git", path);
		if (stat(g, &sb) == 0) {
			snprintf(found, sizeof(found), "%s", path);
			break;
		}
		slash = strrchr(path, '/');
		if (!slash || slash == path)
			break;
		*slash = '\0';
	}
	return found[0] ? xstrdup(found) : NULL;
}

/* update the active workspace's project from the active pane cwd */
void
wmupdateproject(void)
{
	extern int wm_project_git;
	char *cwd, *root;

	if (!wm_project_git || !wmpane)
		return;
	if (!(cwd = getcwd_by_pid(wmpane->pid)))
		return;
	root = gitroot(cwd);
	free(cwd);
	if (root) {
		free(wmactivewsp()->project);
		wmactivewsp()->project = root;
	}
}

/* append a fresh tab to the active workspace and make it current */
static WmTab *
wmnewtab(void)
{
	WmTab *t, **grown;

	if (!(t = calloc(1, sizeof(*t))))
		return NULL;
	t->id = wmnextid++;
	t->name = xstrdup("tab");
	t->root = newnode(newpane());
	t->active = t->root;
	grown = realloc(wmactivewsp()->tabs, (wmactivewsp()->ntab + 1) * sizeof(WmTab *));
	if (!grown) {
		free(t->root->pane);
		free(t->root);
		free(t->name);
		free(t);
		return NULL;
	}
	wmactivewsp()->tabs = grown;
	wmactivewsp()->tabs[wmactivewsp()->ntab] = t;
	wmactivewsp()->ctab = wmactivewsp()->ntab++;
	return t;
}

/* create a workspace with one tab and append it to the table; returns it */
static WmWs *
wmwsnew(void)
{
	WmWs *ws, **grown;

	if (!(ws = calloc(1, sizeof(*ws))))
		return NULL;
	ws->id = wmnextid++;
	ws->name = xstrdup("ws");
	ws->tabs = calloc(1, sizeof(WmTab *));
	if (!ws->tabs) {
		free(ws->name);
		free(ws);
		return NULL;
	}
	grown = realloc(wss, (nws + 1) * sizeof(WmWs *));
	if (!grown) {
		free(ws->tabs);
		free(ws->name);
		free(ws);
		return NULL;
	}
	wss = grown;
	wss[nws] = ws;
	cws = nws++;
	/* first tab: on failure drop the workspace so the table stays valid */
	if (!wmnewtab()) {
		nws--;
		cws = nws ? nws - 1 : 0;
		free(ws->tabs);
		free(ws->name);
		free(ws);
		wss[nws] = NULL;
		return NULL;
	}
	return ws;
}

void
wminit(void)
{
	WmWs *ws;

	if (!(ws = wmwsnew()))
		die("wm: out of memory\n");
	wmpane = ws->tabs[0]->root->pane;
	stsetpane(wmpane);
}

/* walk all leaves of the active tab */
static int
leaves(WmNode *n, WmNode **out, int cap)
{
	int k = 0;

	if (!n || cap <= 0)
		return 0;
	if (!n->a && !n->b) {
		out[0] = n;
		return 1;
	}
	k += leaves(n->a, out, cap);
	k += leaves(n->b, out + k, cap - k);
	return k;
}

void
wmfdset(fd_set *rfd, int *maxfd, WmPane *active)
{
	WmNode *lv[64];
	int n, i, j, fd;

	n = leaves(curtab()->root, lv, 64);
	for (i = 0; i < n; i++) {
		WmPane *p = lv[i]->pane;
		/* close fds of panes whose child exited, at this safe point
		 * (never inside the signal handler or a live pselect) */
		if (p->exited && p->cmdfd >= 0 && p != active) {
			close(p->cmdfd);
			p->cmdfd = -1;
		}
		fd = p->cmdfd;
		if (fd < 0 || (active && p == active))
			continue;
		FD_SET(fd, rfd);
		if (fd > *maxfd)
			*maxfd = fd;
	}
	/* also poll panes in background tabs/workspaces so their output
	 * cannot block */
	for (j = 0; j < nws; j++) {
		int tj;
		for (tj = 0; tj < wss[j]->ntab; tj++) {
			WmTab *t = wss[j]->tabs[tj];
			if (t == curtab())
				continue;
			n = leaves(t->root, lv, 64);
			for (i = 0; i < n; i++) {
				WmPane *p = lv[i]->pane;
				if (p->exited && p->cmdfd >= 0 && p != active) {
					close(p->cmdfd);
					p->cmdfd = -1;
				}
				fd = p->cmdfd;
				if (fd < 0 || (active && p == active))
					continue;
				FD_SET(fd, rfd);
				if (fd > *maxfd)
					*maxfd = fd;
			}
		}
	}
	/* collect dead panes of the active tab first, then close: wmclose()
	 * restructures the tree and relayouts, so mutating while walking the
	 * lv[] snapshot is unsafe. Background tabs only get their fd closed
	 * (done above); their leaves are reaped when the tab becomes current. */
	{
		WmNode *dead[64];
		int nd = 0;
		n = leaves(curtab()->root, lv, 64);
		for (i = 0; i < n && nd < 64; i++) {
			WmPane *p = lv[i]->pane;
			if (p->exited && p->cmdfd < 0 && p != active && p->node->parent)
				dead[nd++] = p->node;
		}
		for (i = 0; i < nd; i++)
			wmclose(dead[i]);
	}
}

int
wmfdread(fd_set *rfd)
{
	WmNode *lv[64];
	WmPane *active = wmactivepane();
	int n, i, j, fd, ready = 0;

	n = leaves(curtab()->root, lv, 64);
	for (i = 0; i < n; i++) {
		/* run() already read the active pane this wakeup; reading its
		 * (blocking) fd again here would stall the loop until more
		 * output arrives -- mirror wmfdset(), which excludes it */
		if (lv[i]->pane == active)
			continue;
		fd = lv[i]->pane->cmdfd;
		if (fd < 0 || lv[i]->pane->exited || !FD_ISSET(fd, rfd))
			continue;
		stsetpane(lv[i]->pane);
		ttyread();
		ready = 1;
	}
	for (j = 0; j < nws; j++) {
		int tj;
		for (tj = 0; tj < wss[j]->ntab; tj++) {
			WmTab *t = wss[j]->tabs[tj];
			if (t == curtab())
				continue;
			n = leaves(t->root, lv, 64);
			for (i = 0; i < n; i++) {
				fd = lv[i]->pane->cmdfd;
				if (fd < 0 || lv[i]->pane->exited || !FD_ISSET(fd, rfd))
					continue;
				stsetpane(lv[i]->pane);
				ttyread();
				ready = 1;
			}
		}
	}
	if (ready)
		stsetpane(wmpane);
	return ready;
}

void
wmrestorepane(void)
{
	stsetpane(wmpane);
}

/*
 * A child exited. For a non-active pane, close its pty and mark it exited so
 * the event loop stops polling a dead fd. Pure pointer walk + close(), safe in
 * a signal handler (no allocation). Returns the pane, or NULL if not found.
 */
WmPane *
wmreapexited(pid_t p)
{
	WmNode *lv[64];
	int n, i, j;

	for (j = 0; j < nws; j++) {
		int tj;
		for (tj = 0; tj < wss[j]->ntab; tj++) {
			n = leaves(wss[j]->tabs[tj]->root, lv, 64);
			for (i = 0; i < n; i++) {
				WmPane *pane = lv[i]->pane;
				if (pane && pane->pid == p && pane != wmpane) {
					/* mark only: closing the fd here would invalidate the fd_set
					 * that the interrupted pselect is still using */
					pane->exited = 1;
					return pane;
				}
			}
		}
	}
	return NULL;
}

/* number of leaves in the active tab */
int
wmleafcount(void)
{
	WmNode *lv[64];
	return leaves(curtab()->root, lv, 64);
}

int
wmprofilenow(void)
{
	extern int wmprofile;
	return wmprofile;
}

/* index of the leaf pane whose shell is pid or an ancestor of pid, else -1 */
int
wmpaneofpid(int pid)
{
	WmNode *lv[64];
	int n, i, cur, guard;

	n = leaves(curtab()->root, lv, 64);
	/* walk pid's ancestor chain; match each against a pane shell */
	for (cur = pid, guard = 0; cur > 0 && guard < 64; guard++) {
		char path[64], buf[64];
		int ppid = 0, fd;

		for (i = 0; i < n; i++) {
			WmPane *p = lv[i]->pane;
			if (p && (int)p->pid == cur)
				return i;
		}
		snprintf(path, sizeof(path), "/proc/%d/stat", cur);
		if ((fd = open(path, O_RDONLY)) < 0)
			break;
		{
			int r = read(fd, buf, sizeof(buf) - 1);
			close(fd);
			if (r <= 0)
				break;
			buf[r] = '\0';
		}
		/* ppid is the field after the ')' that closes comm */
		{
			char *rp = strrchr(buf, ')');
			if (!rp || sscanf(rp + 1, " %*c %d", &ppid) != 1)
				break;
		}
		if (ppid == cur)
			break;
		cur = ppid;
	}
	return -1;
}
/* session persistence is active only when configured, the profile allows it,
 * and SQLite support is compiled in */
int
wmsessionenabled(void)
{
	extern int wm_session_enabled;
	extern WmProfile wmprofiles[];
	extern int wmprofile;

	return wm_session_enabled && wmprofiles[wmprofile].persist &&
		session_available();
}

/* mkdir -p for the session path's parent directory */
void
wmmkdirp(const char *path)
{
	char tmp[PATH_MAX], *p;
	struct stat sb;

	if (!path || !*path)
		return;
	snprintf(tmp, sizeof(tmp), "%s", path);
	for (p = tmp + 1; *p; p++) {
		if (*p != '/')
			continue;
		*p = '\0';
		if (stat(tmp, &sb) != 0)
			mkdir(tmp, 0700);
		*p = '/';
	}
	if (stat(tmp, &sb) != 0)
		mkdir(tmp, 0700);
}

/* resolved database path: config override, else XDG state dir */
const char *
wmsessionpath(void)
{
	extern char wm_session_path[];
	static char path[PATH_MAX];
	char *dir;

	if (wm_session_path[0])
		return wm_session_path;
	dir = getenv("XDG_STATE_HOME");
	if (dir && *dir)
		snprintf(path, sizeof(path), "%s/st/st.sqlite3", dir);
	else
		snprintf(path, sizeof(path), "%s/.local/state/st/st.sqlite3",
			getenv("HOME") ? getenv("HOME") : ".");
	return path;
}

int
wmmodeget(void)
{
	return wmmode;
}

void
wmtitle(WmPane *p, const char *s)
{
	if (!p)
		return;
	free(p->title);
	p->title = s ? xstrdup(s) : NULL;
}

/* flatten one tab's tree into rows; parent is the dense row index */
static int
flatnode(WmWs *ws, WmTab *tab, WmNode *n, int parent, int slot, SessionRow *rows, int i, int cap)
{
	SessionRow *r;

	if (i >= cap)
		return i;
	r = &rows[i];

	r->ws = ws->id;
	r->wsname = ws->name;
	r->project = ws->project;
	r->tab = tab->id;
	r->tabname = tab->name;
	r->pane = i;
	r->parent = parent;
	r->slot = slot;
	r->split = n->split;
	r->ratio = n->ratio;
	r->leaf = (!n->a && !n->b);
	r->cwd = n->pane ? n->pane->cwd : NULL;
	r->title = n->pane ? n->pane->title : NULL;
	r->cmd = NULL;
	i++;
	if (n->a)
		i = flatnode(ws, tab, n->a, r->pane, 0, rows, i, cap);
	if (n->b)
		i = flatnode(ws, tab, n->b, r->pane, 1, rows, i, cap);
	return i;
}

int
wmflatten(SessionRow **out, int *n)
{
	int cap = 4096, k = 0, w, t;
	SessionRow *rows = calloc(cap, sizeof(SessionRow));

	if (!rows)
		return -1;
	for (w = 0; w < nws; w++)
		for (t = 0; t < wss[w]->ntab; t++) {
			if (k >= cap)
				break;
			k = flatnode(wss[w], wss[w]->tabs[t], wss[w]->tabs[t]->root,
				-1, 0, rows, k, cap);
		}
	*out = rows;
	*n = k;
	return 0;
}

/* rebuild a tree from rows (pos-indexed, parent/slot) */
static WmNode *
buildnode(const SessionRow *rows, int n, int idx)
{
	WmNode *nd;
	int i;

	if (!(nd = calloc(1, sizeof(*nd))))
		die("wm: out of memory\n");
	nd->ratio = rows[idx].ratio > 0 ? rows[idx].ratio : 0.5f;
	nd->split = rows[idx].split;
	if (rows[idx].leaf) {
		if (!(nd->pane = calloc(1, sizeof(WmPane))))
			die("wm: out of memory\n");
		nd->pane->cmdfd = -1;
		nd->pane->node = nd;
		nd->pane->cwd = rows[idx].cwd ? xstrdup(rows[idx].cwd) : NULL;
		nd->pane->title = rows[idx].title ? xstrdup(rows[idx].title) : NULL;
		return nd;
	}
	/* children must come after the parent; stop at the first one that does
	 * not descend from this node to keep the walk bounded and acyclic */
	for (i = idx + 1; i < n; i++) {
		if (rows[i].parent != rows[idx].pane)
			continue;
		if (rows[i].slot == 0 && !nd->a)
			nd->a = buildnode(rows, n, i);
		else if (rows[i].slot == 1 && !nd->b)
			nd->b = buildnode(rows, n, i);
	}
	/* a split with no children (corrupt/incomplete rows) is a leaf */
	if (!nd->a && !nd->b) {
		if (!(nd->pane = calloc(1, sizeof(WmPane))))
			die("wm: out of memory\n");
		nd->pane->cmdfd = -1;
		nd->pane->node = nd;
	}
	return nd;
}

int
wmrebuild(const SessionRow *rows, int n)
{
	WmWs *ws, **grown;
	WmTab *tab, **tg;
	WmNode *root;
	int i, j, w, k, start;

	if (n <= 0)
		return -1;
	/* drop the tree wminit created */
	while (nws > 0) {
		WmWs *old = wss[--nws];
		int t, x;
		for (t = 0; t < old->ntab; t++) {
			WmTab *ot = old->tabs[t];
			WmNode *lv[64];
			int nl = leaves(ot->root, lv, 64);
			for (x = 0; x < nl; x++)
				if (lv[x]->pane->cmdfd >= 0)
					close(lv[x]->pane->cmdfd);
			freeleaf(ot->root);
			free(ot->name);
			free(ot);
		}
		free(old->tabs);
		free(old->name);
		free(old->project);
		free(old);
	}
	free(wss);
	wss = NULL;
	cws = 0;

	for (i = 0; i < n; ) {
		int wsid = rows[i].ws;
		ws = calloc(1, sizeof(*ws));
		if (!ws)
			die("wm: out of memory\n");
		ws->id = wmnextid++;
		ws->name = xstrdup(rows[i].wsname ? rows[i].wsname : "ws");
		ws->project = rows[i].project ? xstrdup(rows[i].project) : NULL;
		ws->tabs = NULL;
		for (j = i; j < n && rows[j].ws == wsid; ) {
			int tabid = rows[j].tab;
			start = j;
			while (j < n && rows[j].ws == wsid && rows[j].tab == tabid)
				j++;
			tab = calloc(1, sizeof(*tab));
			if (!tab)
				die("wm: out of memory\n");
			tab->id = wmnextid++;
			tab->name = xstrdup(rows[start].tabname ? rows[start].tabname : "tab");
			/* build this tab's tree from rows[start..j) with a local
			 * base so parent positions index within the slice */
			{
				int cnt = j - start, q;
				SessionRow *slice = calloc(cnt, sizeof(SessionRow));
				if (!slice)
					die("wm: out of memory\n");
				for (q = 0; q < cnt; q++) {
					slice[q] = rows[start + q];
					if (slice[q].parent >= 0)
						slice[q].parent -= start;
				}
				root = buildnode(slice, cnt, 0);
				free(slice);
			}
			tab->root = root;
			tab->active = root;
			{
				WmNode *nd = root;
				while (nd->a || nd->b)
					nd = nd->a ? nd->a : nd->b;
				tab->active = nd;
			}
			tg = realloc(ws->tabs, (ws->ntab + 1) * sizeof(WmTab *));
			if (!tg)
				die("wm: out of memory\n");
			ws->tabs = tg;
			ws->tabs[ws->ntab++] = tab;
		}
		ws->ctab = 0;
		grown = realloc(wss, (nws + 1) * sizeof(WmWs *));
		if (!grown)
			die("wm: out of memory\n");
		wss = grown;
		wss[nws++] = ws;
		i = j;
	}
	cws = 0;
	/* allocate screen state for every leaf before anything draws */
	for (w = 0; w < nws; w++) {
		int t;
		for (t = 0; t < wss[w]->ntab; t++) {
			WmNode *lv[64];
			k = leaves(wss[w]->tabs[t]->root, lv, 64);
			for (i = 0; i < k; i++) {
				stsetpane(lv[i]->pane);
				tnew(1, 1);
			}
		}
	}
	wmpane = wss[cws]->tabs[0]->active->pane;
	stsetpane(wmpane);
	return 0;
}

/* refresh each live pane's cached cwd from /proc before snapshotting */
static void
wmrefreshcwd(void)
{
	WmNode *lv[64];
	int n, i, j;

	for (j = 0; j < wmactivewsp()->ntab; j++) {
		n = leaves(wmactivewsp()->tabs[j]->root, lv, 64);
		for (i = 0; i < n; i++) {
			WmPane *p = lv[i]->pane;
			char *cwd;

			if (!p || p->pid <= 0)
				continue;
			if (!(cwd = getcwd_by_pid(p->pid)))
				continue;
			free(p->cwd);
			p->cwd = cwd;
		}
	}
}

void
wmsave(const char *name)
{
	SessionRow *rows;
	int n;

	if (!session_available())
		return;	wmrefreshcwd();
	if (wmflatten(&rows, &n) < 0)
		return;
	session_save(name, rows, n);
	free(rows);
}

void
wmrestore(const char *name)
{
	SessionRow *rows;
	int n;

	if (!session_available())
		return;
	if (session_restore(name, &rows, &n) < 0)
		return;
	wmrebuild(rows, n);
	free(rows);
}

/* restore the most recently active session, if any */
void
wmrestorelatest(void)
{
	SessionRow *rows;
	int n;
	char name[64];

	if (!session_available())
		return;
	if (session_restorelatest(&rows, &n, name, sizeof(name)) < 0)
		return;
	wmsetsessionname(name);
	wmrebuild(rows, n);
	free(rows);
}

void
wmmarkdirty(void)
{
	wmdirty = 1;
	clock_gettime(CLOCK_MONOTONIC, &wmdirtyts);
}

void
wmsetsessionname(const char *name)
{
	if (!name || !*name)
		return;
	snprintf(wmsessname, sizeof(wmsessname), "%s", name);
}

/* flush pending structural changes to the session database */
void
wmflushsession(void)
{
	if (!wmdirty || !wmsessionenabled())
		return;
	wmsave(wmsessname);
	wmdirty = 0;
}

/* is there a dirty session waiting on the autosave deadline? */
int
wmsessionpending(void)
{
	return wmdirty && wmsessionenabled();
}

/* milliseconds left before the 500ms autosave deadline (<= 0 means due) */
double
wmflushremain(void)
{
	struct timespec now;
	double ms;

	clock_gettime(CLOCK_MONOTONIC, &now);
	ms = 500 - TIMEDIFF(now, wmdirtyts);
	return ms;
}

/* spawn a shell for every visible leaf that has no pty yet (restored panes) */
void
wmspawnpending(void)
{
	WmNode *lv[64];
	int n, i, j, w;

	for (w = 0; w < nws; w++)
	for (j = 0; j < wss[w]->ntab; j++) {
		n = leaves(wss[w]->tabs[j]->root, lv, 64);
		for (i = 0; i < n; i++) {
			WmPane *p = lv[i]->pane;
			if (p && p->cmdfd < 0) {
				stsetpane(p);
				tnew(1, 1);
				ttynewpane(p, p->cwd, NULL, NULL, NULL, NULL);
			}
		}
		relayouttab(wss[w]->tabs[j]);
	}
	stsetpane(wmpane);
	wmupdateproject();
}

/*
 * Handle one IPC request line. On success writes "OK\n<data>.\n" into out
 * (data optional) and returns 0; on error writes "ERR <code> <msg>\n" and
 * returns the code.
 */
int
wmipccommand(char *line, char *out, size_t outsz)
{
	char *verb, *arg, *save = NULL;

	verb = strtok_r(line, " \t\n", &save);
	if (!verb) {
		snprintf(out, outsz, "ERR 400 empty request\n");
		return 400;
	}
	arg = strtok_r(NULL, " \t\n", &save);

	if (!strcmp(verb, "ping")) {
		snprintf(out, outsz, "OK\npong\n.\n");
	} else if (!strcmp(verb, "info")) {
		snprintf(out, outsz, "OK\npid\t%d\nprofile\t%d\nactive_ws\t%d\n"
			"ws\t%d\ntab\t%d\n.\n", (int)getpid(), 1, wmactivewsp()->id,
			wmactivewsp()->ntab, wmactivewsp()->ctab);
	} else if (!strcmp(verb, "ws") && arg) {
		if (!strcmp(arg, "list")) {
			int i;
			snprintf(out, outsz, "OK\n");
			for (i = 0; i < nws; i++)
				snprintf(out + strlen(out), outsz - strlen(out),
					"%d\t%s%s\n", wss[i]->id, wss[i]->name,
					i == cws ? "\tactive" : "");
			snprintf(out + strlen(out), outsz - strlen(out), ".\n");
		} else if (!strcmp(arg, "new")) {
			WmWs *ws = wmwsnew();
			if (!ws) {
				snprintf(out, outsz, "ERR 500 out of memory\n");
				return 500;
			}
			spawnpane(ws->tabs[0]->root->pane, NULL);
			snprintf(out, outsz, "OK\n%d\n.\n", ws->id);
		} else if (!strcmp(arg, "switch")) {
			char *id = strtok_r(NULL, " \t\n", &save);
			int n = id ? atoi(id) : -1, k;
			for (k = 0; k < nws && wss[k]->id != n; k++)
				;
			if (k == nws) {
				snprintf(out, outsz, "ERR 400 no such workspace\n");
				return 400;
			}
			wmwsactivate(n);
			snprintf(out, outsz, "OK\n.\n");
		} else if (!strcmp(arg, "rename")) {
			char *id = strtok_r(NULL, " \t\n", &save);
			char *nm = strtok_r(NULL, "\n", &save);
			if (id && nm)
				wmwsrename(atoi(id), nm);
			snprintf(out, outsz, "OK\n.\n");
		} else if (!strcmp(arg, "close")) {
			char *id = strtok_r(NULL, " \t\n", &save);
			int n = id ? atoi(id) : -1, k;
			for (k = 0; k < nws && wss[k]->id != n; k++)
				;
			if (k == nws) {
				snprintf(out, outsz, "ERR 400 no such workspace\n");
				return 400;
			}
			wmwsclose(n);
			snprintf(out, outsz, "OK\n.\n");
		} else
			snprintf(out, outsz, "OK\n.\n");
	} else if (!strcmp(verb, "tab") && arg) {
		if (!strcmp(arg, "list")) {
			char *wid = strtok_r(NULL, " \t\n", &save);
			WmWs *w = wmactivewsp();
			int i;
			if (wid) {
				int k;
				w = NULL;
				for (k = 0; k < nws; k++)
					if (wss[k]->id == atoi(wid)) { w = wss[k]; break; }
				if (!w) {
					snprintf(out, outsz, "ERR 400 no such workspace\n");
					return 400;
				}
			}
			snprintf(out, outsz, "OK\n");
			for (i = 0; i < w->ntab; i++)
				snprintf(out + strlen(out), outsz - strlen(out),
					"%d\t%s%s\n", w->tabs[i]->id,
					w->tabs[i]->name ? w->tabs[i]->name : "tab",
					(w == wmactivewsp() && i == w->ctab) ? "\tactive" : "");
			snprintf(out + strlen(out), outsz - strlen(out), ".\n");
		} else if (!strcmp(arg, "rename") && save) {
			char *nm = strtok_r(NULL, "\n", &save);
			if (nm)
				wmtabrename(curtab()->id, nm);
			snprintf(out, outsz, "OK\n.\n");
		} else if (!strcmp(arg, "new")) {
			WmTab *t;
			if (!(t = wmnewtab())) {
				snprintf(out, outsz, "ERR 500 out of memory\n");
				return 500;
			}
			spawnpane(t->active->pane, NULL);
			snprintf(out, outsz, "OK\n.\n");
		} else if (!strcmp(arg, "switch")) {
			char *id = strtok_r(NULL, " \t\n", &save);
			int n = id ? atoi(id) : -1;
			if (n < 0) {
				snprintf(out, outsz, "ERR 400 bad argument\n");
				return 400;
			}
			wmtabactivate(wmactivewsp()->id, n);
			snprintf(out, outsz, "OK\n.\n");
		} else
			snprintf(out, outsz, "OK\n.\n");
	} else if ((!strcmp(verb, "pane") || !strcmp(verb, "term")) && arg) {
		if (!strcmp(arg, "list")) {
			WmNode *lv[64];
			int nl = leaves(curtab()->root, lv, 64), x;
			snprintf(out, outsz, "OK\n");
			for (x = 0; x < nl; x++)
				snprintf(out + strlen(out), outsz - strlen(out),
					"%d\t%s\t%d\n", x,
					lv[x]->pane->title ? lv[x]->pane->title : "shell",
					(int)lv[x]->pane->pid);
			snprintf(out + strlen(out), outsz - strlen(out), ".\n");
		} else if (!strcmp(arg, "new") || !strcmp(arg, "split")) {
			char *dir = strtok_r(NULL, " \t\n", &save);
			if (!dir || !strcmp(dir, "h"))
				wmsplit(wmpane, 'h');
			else if (!strcmp(dir, "v"))
				wmsplit(wmpane, 'v');
			else {
				snprintf(out, outsz, "ERR 400 bad argument\n");
				return 400;
			}
			snprintf(out, outsz, "OK\n.\n");
		} else if (!strcmp(arg, "kill")) {
			char *id = strtok_r(NULL, " \t\n", &save);
			WmNode *lv[64];
			int n = id ? atoi(id) : -1, nl = leaves(curtab()->root, lv, 64);
			if (n < 0 || n >= nl || !lv[n]->parent) {
				snprintf(out, outsz, "ERR 409 cannot kill\n");
				return 409;
			}
			wmclose(lv[n]);
			snprintf(out, outsz, "OK\n.\n");
		} else if (!strcmp(arg, "close")) {
			if (wmpane->node->parent)
				wmclose(wmpane->node);
			snprintf(out, outsz, "OK\n.\n");
		} else if (!strcmp(arg, "ratio")) {
			char *d = strtok_r(NULL, " \t\n", &save);
			if (!d) {
				snprintf(out, outsz, "ERR 400 bad argument\n");
				return 400;
			}
			wmratio(wmpane->node, atof(d));
			snprintf(out, outsz, "OK\n.\n");
		} else if (!strcmp(arg, "equalize")) {
			wmequalize(curtab());
			snprintf(out, outsz, "OK\n.\n");
		} else if (!strcmp(arg, "focus")) {
			char *id = strtok_r(NULL, " \t\n", &save);
			int n = id ? atoi(id) : -1;
			if (n < 0 || n >= wmleafcount()) {
				snprintf(out, outsz, "ERR 400 bad argument\n");
				return 400;
			}
			wmpaneactivate(n);
			snprintf(out, outsz, "OK\n.\n");
		} else
			snprintf(out, outsz, "OK\n.\n");
	} else if (!strcmp(verb, "session") && arg) {
		if (!strcmp(arg, "save")) {
			char *nm = strtok_r(NULL, " \t\n", &save);
			wmsave(nm ? nm : "default");
			snprintf(out, outsz, "OK\n.\n");
		} else if (!strcmp(arg, "list")) {
			char buf[1024];
			if (session_listbuf(buf, sizeof(buf)) >= 0)
				snprintf(out, outsz, "OK\n%s.\n", buf);
			else
				snprintf(out, outsz, "OK\n.\n");
		} else
			snprintf(out, outsz, "OK\n.\n");
	} else if (!strcmp(verb, "wm") && arg) {
		if (!strcmp(arg, "enter"))
			wmmode = WM_MENU;
		else if (!strcmp(arg, "quick"))
			wmmode = WM_QUICK, wmsel = 0;
		else if (!strcmp(arg, "exit"))
			wmmode = WM_OFF;
		else if (!strcmp(arg, "sidebar")) {
			char *sub = strtok_r(NULL, " \t\n", &save);
			if (sub && !strcmp(sub, "show"))
				sb_show();
			else if (sub && !strcmp(sub, "hide"))
				sb_hide();
			else if (sub && !strcmp(sub, "toggle"))
				sb_toggle();
			else {
				snprintf(out, outsz, "ERR 400 bad argument\n");
				return 400;
			}
		}
		snprintf(out, outsz, "OK\n.\n");
	} else if (!strcmp(verb, "palette") && arg) {
		if (!strcmp(arg, "show"))
			pa_show();
		else if (!strcmp(arg, "hide"))
			pa_hide();
		else if (!strcmp(arg, "toggle"))
			pa_toggle();
		else if (!strcmp(arg, "exec")) {
			char *id = strtok_r(NULL, " \t\n", &save);
			if (!id || pa_exec(id) < 0) {
				snprintf(out, outsz, "ERR 404 not found\n");
				return 404;
			}
		}
		snprintf(out, outsz, "OK\n.\n");
	} else {
		snprintf(out, outsz, "ERR 400 unknown request\n");
		return 400;
	}
	return 0;
}

const char *
wmwsname(void)
{
	return wmactivewsp()->name;
}

const char *
wmtabname(void)
{
	return curtab()->name;
}

/*
 * Fill lines[] with overlay text rows (static storage, valid until next call)
 * and set *nsel to the selected row and *n to the row count. Returns 0 when
 * there is no overlay to draw.
 */
int
wmoverlaylines(char **lines, int *nsel, int *n)
{
	WmTab *t = curtab();
	WmNode *lv[64];
	int k, i;

	if (wmmode == WM_OFF)
		return 0;

	lines[0] = wmbuf;
	*nsel = 0;
	*n = 1;

	if (wmmode == WM_RENAME) {
		static char hdr[64];
		snprintf(hdr, sizeof(hdr), "rename %s: ", t->name ? t->name : "tab");
		lines[0] = hdr;
		return 1;
	}

	if (wmmode == WM_QUICK) {
		static char qrows[64][96];
		static WmPane *qtgt[64];
		int q = 0, wi, ti, pi;
		for (wi = 0; wi < nws && q < 63; wi++) {
			snprintf(qrows[q], 96, "%s%s",
				wss[wi]->name, wi == cws ? " *" : "");
			qtgt[q++] = NULL;
			for (ti = 0; ti < wss[wi]->ntab && q < 63; ti++) {
				WmNode *ql[64];
				int qn = leaves(wss[wi]->tabs[ti]->root, ql, 64);
				for (pi = 0; pi < qn && q < 63; pi++) {
					snprintf(qrows[q], 96, "  %s %d: %s",
						wss[wi]->tabs[ti]->name ? wss[wi]->tabs[ti]->name : "tab",
						pi, ql[pi]->pane->title ? ql[pi]->pane->title : "shell");
					qtgt[q++] = ql[pi]->pane;
				}
			}
		}
		for (i = 0; i < q; i++)
			lines[i] = qrows[i];
		wmquickset(qtgt, q);
		*n = q;
		*nsel = wmsel % (q ? q : 1);
		return 1;
	}

	k = leaves(t->root, lv, 64);
	for (i = 0; i < k && i < 63; i++) {
		static char rows[64][96];
		snprintf(rows[i], 96, "%s pane %d", t->name ? t->name : "tab", i);
		lines[i] = rows[i];
	}
	if (k > 63)
		k = 63;
	*n = k;
	*nsel = wmsel % (k ? k : 1);
	return 1;
}

/* does ksym/state match the configured wm entry key? */
static int
entrymatch(KeySym ksym, unsigned int state)
{
	extern unsigned int wm_entry;
	extern unsigned long wm_entrykey;

	if (!wm_entrykey)
		return 0;
	if (ksym != (KeySym)wm_entrykey)
		return 0;
	return wm_entry == (state & ~(LockMask | Mod2Mask));
}

int
wmkey(XKeyEvent *e, KeySym ksym, char *buf, int len)
{
	if (wmmode == WM_OFF) {
		if (entrymatch(ksym, e->state)) {
			wmmode = WM_MENU;
			wmsel = 0;
			return 1;
		}
		return 0;
	}

	/* interaction mode active: consume everything */
	switch (wmmode) {
	case WM_RENAME:
		if (ksym == XK_Return) {
			wmbuf[wmbuflen] = '\0';
			wmtabrename(curtab()->id, wmbuflen ? wmbuf : "tab");
			wmmode = WM_OFF;
		} else if (ksym == XK_Escape) {
			wmmode = WM_OFF;
		} else if (ksym == XK_BackSpace) {
			if (wmbuflen > 0) wmbuflen--;
		} else if (len > 0) {
			int i;
			for (i = 0; i < len && wmbuflen < (int)sizeof(wmbuf)-1; i++)
				wmbuf[wmbuflen++] = buf[i];
		}
		tfulldirt();
		return 1;
	case WM_MENU:
	case WM_QUICK:
	default:
		if (ksym == XK_Escape) {
			wmmode = WM_OFF;
		} else if (ksym == XK_Return) {
			if (wmmode == WM_QUICK && wmsel >= 0 && wmsel < wmqn && wmqtgt[wmsel]) {
				WmPane *tp = wmqtgt[wmsel];
				int wi, ti;
				wmmode = WM_OFF;
				for (wi = 0; wi < nws; wi++) {
					for (ti = 0; ti < wss[wi]->ntab; ti++) {
						WmNode *ql[64];
						int qn = leaves(wss[wi]->tabs[ti]->root, ql, 64), pi;
						for (pi = 0; pi < qn; pi++)
							if (ql[pi]->pane == tp) {
								cws = wi;
								wss[wi]->ctab = ti;
								wmactivate(tp);
								goto done;
							}
					}
				}
			}
			wmmode = WM_OFF;
			wmactivate(wmpane);
		} else if (ksym == 's') {
			wmsplit(wmpane, 'h');
			wmmode = WM_OFF;
		} else if (ksym == 'v') {
			wmsplit(wmpane, 'v');
			wmmode = WM_OFF;
		} else if (ksym == 'x') {
			WmNode *n = wmpane->node;
			if (n->parent) wmclose(n);
			wmmode = WM_OFF;
		} else if (ksym == 'r') {
			wmmode = WM_RENAME;
			wmbuflen = 0;
			wmbuf[0] = '\0';
		} else if (ksym == XK_Tab || ksym == XK_Down || ksym == 'j') {
			wmsel++;
		} else if (ksym == XK_ISO_Left_Tab || ksym == XK_Up || ksym == 'k') {
			wmsel--;
		}
		if (wmsel < 0) wmsel = 0;
		tfulldirt();
		return 1;
	}
done:
	return 1;
}

void
wmsetgap(int g)
{
	panegap = g < 0 ? 0 : g;
}

/*
 * Emit leaf rectangles for the visible tree under n, laid out in rect.
 * Returns the number of leaves written (bounded by cap).
 */
static int
rects(WmNode *n, WmRect r, WmRect *out, int cap)
{
	if (!n || cap <= 0)
		return 0;
	if (!n->a && !n->b) {
		out[0] = r;
		return 1;
	}
	if (n->split == 'h') {
		int aw = (int)((r.w - panegap) * n->ratio);
		WmRect ra = { r.x, r.y, aw, r.h };
		WmRect rb = { r.x + aw + panegap, r.y, r.w - aw - panegap, r.h };
		int k = rects(n->a, ra, out, cap);
		return k + rects(n->b, rb, out + k, cap - k);
	} else {
		int ah = (int)((r.h - panegap) * n->ratio);
		WmRect ra = { r.x, r.y, r.w, ah };
		WmRect rb = { r.x, r.y + ah + panegap, r.w, r.h - ah - panegap };
		int k = rects(n->a, ra, out, cap);
		return k + rects(n->b, rb, out + k, cap - k);
	}
}

int
wmrects(WmNode *n, WmRect r, WmRect *out, int cap)
{
	return rects(n, r, out, cap);
}

void
wmresize(int w, int h)
{
	wmwidth = w;
	wmheight = h;
}

int
wmwinwidth(void)
{
	return wmwidth;
}

int
wmwinheight(void)
{
	return wmheight;
}

void
wmcellmetrics(int cw, int ch)
{
	wmcellw = cw > 0 ? cw : 1;
	wmcellh = ch > 0 ? ch : 1;
}

int
wmleaves(WmNode **out, int cap)
{
	return leaves(curtab()->root, out, cap);
}

static void
relayouttab(WmTab *t)
{
	WmRect full = { 0, 0, wmwidth, wmheight };
	WmRect rects_[64];
	int n, i, nl, cw, ch;
	WmNode *lv[64];

	if (!t || !t->root)
		return;
	n = wmrects(t->root, full, rects_, 64);
	nl = leaves(t->root, lv, 64);
	for (i = 0; i < n && i < nl; i++) {
		WmPane *p = lv[i]->pane;
		cw = rects_[i].w > 0 ? rects_[i].w / wmcellw : 1;
		ch = rects_[i].h > 0 ? rects_[i].h / wmcellh : 1;
		if (cw < 1) cw = 1;
		if (ch < 1) ch = 1;
		if (p->term.col != cw || p->term.row != ch) {
			stsetpane(p);
			tresize(cw, ch);
			if (p->cmdfd >= 0)
				ttyresize(cw, ch);
			p->stale = 0;
		}
	}
}

static void
relayout(void)
{
	relayouttab(curtab());
	stsetpane(wmactivepane());
	tfulldirt();
}

/* allocate a pty-backed shell for p and make it the active pane */
static void
spawnpane(WmPane *p, const char *cwd)
{
	stsetpane(p);
	tnew(1, 1);
	ttynewpane(p, cwd, NULL, NULL, NULL, NULL);
	wmactivate(p);
}

void
wmsplit(WmPane *p, int dir)
{
	extern WmProfile wmprofiles[];
	extern int wmprofile;
	WmNode *leaf = p->node, *nn, *old;
	WmNode *lv[64];
	WmPane *np;

	if (leaves(curtab()->root, lv, 64) >= wmprofiles[wmprofile].maxpanes)
		return;

	np = newpane();
	nn = newnode(np);
	old = newnode(p);
	old->a = leaf->a;
	old->b = leaf->b;
	old->split = leaf->split;
	old->ratio = leaf->ratio;

	leaf->a = old;
	leaf->b = nn;
	leaf->split = dir;
	leaf->ratio = 0.5f;
	leaf->pane = NULL;
	old->parent = leaf;
	nn->parent = leaf;
	p->node = old;

	spawnpane(np, NULL);
	wmmarkdirty();
}

/* remove leaf n, promoting its sibling */
void
wmclose(WmNode *n)
{
	WmNode *sib, *par, *gp, *nl;
	sigset_t chld, old;

	if (!n || n->a || n->b)
		return;
	par = n->parent;
	if (!par) {
		/* last leaf: keep a fresh pane so the tree stays valid */
		return;
	}
	/* closing the pty can deliver SIGCHLD for its shell; sigchld() reads the
	 * active pane through curp, so defer it until the tree and curp are
	 * consistent again */
	sigemptyset(&chld);
	sigaddset(&chld, SIGCHLD);
	sigprocmask(SIG_BLOCK, &chld, &old);
	sib = (par->a == n) ? par->b : par->a;
	gp = par->parent;
	if (gp) {
		if (gp->a == par) gp->a = sib;
		else              gp->b = sib;
		sib->parent = gp;
	} else {
		curtab()->root = sib;
		sib->parent = NULL;
	}
	/* if the active pane is being closed, move to a live leaf in the sibling
	 * subtree before freeing it (otherwise wmpane and curp dangle). */
	if (wmpane == n->pane) {
		for (nl = sib; nl->a || nl->b; nl = nl->a ? nl->a : nl->b)
			;
		wmpane = nl->pane;
	}
	if (n->pane && n->pane->cmdfd >= 0)
		close(n->pane->cmdfd);
	freeleaf(n);
	curtab()->active = wmpane ? wmpane->node : sib;
	stsetpane(wmpane);
	relayout();
	sigprocmask(SIG_SETMASK, &old, NULL);
	wmmarkdirty();
}

void
wmratio(WmNode *n, float delta)
{
	if (!n || (!n->a && !n->b))
		return;
	n->ratio += delta;
	if (n->ratio < 0.1f) n->ratio = 0.1f;
	if (n->ratio > 0.9f) n->ratio = 0.9f;
	relayout();
	wmmarkdirty();
}

static void
equalize(WmNode *n)
{
	if (!n || (!n->a && !n->b))
		return;
	n->ratio = 0.5f;
	equalize(n->a);
	equalize(n->b);
}

void
wmequalize(WmTab *t)
{
	if (!t)
		return;
	equalize(t->root);
	relayout();
	wmmarkdirty();
}

void
wmwsactivate(int id)
{
	int i;

	for (i = 0; i < nws; i++) {
		if (wss[i]->id != id)
			continue;
		cws = i;
		wmactivate(wmactivewsp()->tabs[wmactivewsp()->ctab]->active->pane);
		wmmarkdirty();
		return;
	}
}

void
wmtabactivate(int ws, int tabid)
{
	int i, idx = -1, wi = -1;

	for (i = 0; i < nws; i++)
		if (wss[i]->id == ws) { wi = i; break; }
	if (wi < 0)
		return;
	for (i = 0; i < wss[wi]->ntab; i++)
		if (wss[wi]->tabs[i]->id == tabid) { idx = i; break; }
	if (idx < 0)
		return;
	cws = wi;
	wss[wi]->ctab = idx;
	wmactivate(wss[wi]->tabs[idx]->active->pane);
	wmmarkdirty();
}

void
wmtabrename(int tabid, const char *name)
{
	int i;

	if (!name)
		return;
	for (i = 0; i < wmactivewsp()->ntab; i++) {
		if (wmactivewsp()->tabs[i]->id != tabid)
			continue;
		free(wmactivewsp()->tabs[i]->name);
		wmactivewsp()->tabs[i]->name = xstrdup(name);
		if (i == wmactivewsp()->ctab)
			wmsettitle();
		wmmarkdirty();
		return;
	}
}

void
wmwsrename(int wsid, const char *name)
{
	int i;

	if (!name)
		return;
	for (i = 0; i < nws; i++)
		if (wss[i]->id == wsid) {
			free(wss[i]->name);
			wss[i]->name = xstrdup(name);
			wmsettitle();
			wmmarkdirty();
			return;
		}
}

/* close a workspace and every pane under it; keeps the last one alive */
void
wmwsclose(int id)
{
	WmWs *ws = NULL;
	int i, j, k;
	sigset_t chld, old;

	if (nws <= 1)
		return;
	for (i = 0; i < nws; i++)
		if (wss[i]->id == id) { ws = wss[i]; k = i; break; }
	if (!ws)
		return;
	sigemptyset(&chld);
	sigaddset(&chld, SIGCHLD);
	sigprocmask(SIG_BLOCK, &chld, &old);
	if (cws == k)
		cws = (k + 1 < nws) ? k + 1 : k - 1;
	else if (k < cws)
		cws--;
	for (j = 0; j < ws->ntab; j++) {
		WmTab *t = ws->tabs[j];
		WmNode *lv[64];
		int n = leaves(t->root, lv, 64), x;
		for (x = 0; x < n; x++)
			if (lv[x]->pane->cmdfd >= 0)
				close(lv[x]->pane->cmdfd);
		freeleaf(t->root);
		free(t->name);
		free(t);
	}
	free(ws->tabs);
	free(ws->name);
	free(ws->project);
	free(ws);
	for (i = k; i + 1 < nws; i++)
		wss[i] = wss[i + 1];
	nws--;
	wmactivate(wmactivewsp()->tabs[wmactivewsp()->ctab]->active->pane);
	wmmarkdirty();
	sigprocmask(SIG_SETMASK, &old, NULL);
}

void
wmpaneactivate(int paneid)
{
	WmNode *lv[64];
	int n;

	n = leaves(curtab()->root, lv, 64);
	if (paneid < 0 || paneid >= n)
		return;
	wmactivate(lv[paneid]->pane);
}

/* re-synthesize the window title from the current ws/tab/pane */
static void
wmsettitle(void)
{
	char buf[256];

	snprintf(buf, sizeof(buf), "[%s] %s \xe2\x80\x94 %s",
		wmactivewsp()->name ? wmactivewsp()->name : "ws",
		curtab()->name ? curtab()->name : "tab",
		wmpane && wmpane->title ? wmpane->title : "");
	xapplytitle(buf);
}

void
wmactivate(WmPane *p)
{
	if (!p || !p->node)
		return;
	wmpane = p;
	curtab()->active = p->node;
	stsetpane(p);
	relayout();
	wmsettitle();
}

WmNode *
wmatpoint(int x, int y)
{
	WmRect full = { 0, 0, wmwidth, wmheight };
	WmRect rs[64];
	WmNode *leaves_[64];
	int n, i, nl;

	n = wmrects(curtab()->root, full, rs, 64);
	nl = leaves(curtab()->root, leaves_, 64);
	for (i = 0; i < n && i < nl; i++) {
		if (x >= rs[i].x && x < rs[i].x + rs[i].w &&
		    y >= rs[i].y && y < rs[i].y + rs[i].h)
			return leaves_[i];
	}
	return NULL;
}

static WmRect
activerect(void)
{
	WmRect full = { 0, 0, wmwidth, wmheight };
	WmRect rs[64];
	WmNode *leaves_[64];
	int n, i, nl;

	n = wmrects(curtab()->root, full, rs, 64);
	nl = leaves(curtab()->root, leaves_, 64);
	for (i = 0; i < n && i < nl; i++)
		if (leaves_[i]->pane == wmpane)
			return rs[i];
	return (WmRect){0, 0, 0, 0};
}

int
wmactiveox(void)
{
	return activerect().x;
}

int
wmactiveoy(void)
{
	return activerect().y;
}
