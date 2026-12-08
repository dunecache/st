/* See LICENSE for license details. */
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "palette.h"
#include "wm.h"

enum { PA_MODE_ACTIONS = 0, PA_MODE_PICK_KIND, PA_MODE_AI_ONLY };
enum { PA_LIST = 0, PA_PICK, PA_EDIT };

static struct {
	int vis;
	int sel;
	int n, cap;
	PAItem *items;
	int *view;           /* indices into items after filtering */
	int nm;              /* number of matches */
	int top;             /* first visible match row */
	int shown;           /* rows actually visible (published by x.c) */
	int mode;
	int sub;
	int picked;          /* item index being renamed in PA_EDIT */
	char query[128];
	int qlen;

	int px, py, pw, ph, row0y, rowh;
	int rectvalid;
} pa;

/* --- action registry (static actions) --- */
typedef int (*PArun)(PAItem *it);
typedef struct { const char *id; const char *label; const char *kw; PArun run; } PAAction;

static int
do_newterm(PAItem *it)
{
	(void)it;
	wmsplit(wmactivepane(), 'h');
	return 1;
}
static int
do_splitv(PAItem *it)
{
	(void)it;
	wmsplit(wmactivepane(), 'v');
	return 1;
}
static int
do_equalize(PAItem *it)
{
	(void)it;
	wmequalize(wmactivetabp());
	return 1;
}
static int
do_save(PAItem *it)
{
	(void)it;
	wmsave("default");
	return 1;
}
static int
do_wsrename(PAItem *it)
{
	(void)it;
	pa.sub = PA_PICK;
	pa.mode = PA_MODE_PICK_KIND;
	return 2; /* keep */
}
static int
do_close(PAItem *it)
{
	(void)it;
	return 1;
}

static PAAction actions[] = {
	{ "new.terminal", "New terminal",         "create split pane",   do_newterm },
	{ "split.v",      "Split pane vertical",  "vsplit",              do_splitv },
	{ "pane.equalize", "Equalize panes",      "balance",             do_equalize },
	{ "ws.rename",    "Rename workspace",     "name title",          do_wsrename },
	{ "session.save", "Save session",         "persist snapshot",    do_save },
	{ "palette.close", "Close palette",       "dismiss",             do_close },
};

/* --- matching --- */

/* case-insensitive subsequence match of needle in haystack; returns score>0
 * on match (higher for earlier/contiguous hits), or 0 */
static int
fmatch(const char *needle, const char *hay)
{
	int score = 0, streak = 0, i = 0;
	const char *h;

	if (!needle[0])
		return 1;
	for (h = hay; *h && needle[i]; h++) {
		if (tolower((unsigned char)*h) == tolower((unsigned char)needle[i])) {
			streak++;
			score += streak * 2;
			i++;
		} else {
			streak = 0;
		}
	}
	return needle[i] ? 0 : score + 1;
}

/* match an item against the query; returns 0 if no match */
static int
itemscore(const PAItem *it)
{
	int a = fmatch(pa.query, it->label);
	int b = fmatch(pa.query, it->keywords);
	int c = fmatch(pa.query, it->id);
	int best = a > b ? a : b;
	if (c > best)
		best = c;
	return best;
}

static int
actionable(const PAItem *it)
{
	if (it->action == PA_ACT_NONE)
		return 0;
	if (it->kind == 's' && it->target >= 0)
		return 1;
	return 1;
}

/* append an item if there is room */
static PAItem *
push(void)
{
	if (pa.n >= pa.cap)
		return NULL;
	return &pa.items[pa.n++];
}

static void
additem(const char *id, const char *label, const char *kw, char kind,
	int action, int target)
{
	PAItem *it = push();
	if (!it)
		return;
	snprintf(it->id, sizeof(it->id), "%s", id);
	snprintf(it->label, sizeof(it->label), "%s", label);
	snprintf(it->keywords, sizeof(it->keywords), "%s", kw);
	it->kind = kind;
	it->action = action;
	it->target = target;
	it->score = 0;
}

/* fill items from the registry and live wm state */
int
pa_build(void)
{
	int i, leaf;
	WmTab *tab = wmactivetabp();
	WmWs *ws = wmactivewsp();

	pa.n = 0;
	for (i = 0; i < (int)(sizeof(actions)/sizeof(actions[0])); i++)
		additem(actions[i].id, actions[i].label, actions[i].kw, 'a',
			PA_ACT_STATIC, i);

	if (ws)
		additem("ws.list", "Workspaces", "switch workspace", 'w',
			PA_ACT_WS, ws->id);

	leaf = wmleafcount();
	for (i = 0; i < leaf; i++) {
		char id[48], lab[64];
		snprintf(id, sizeof(id), "pane.focus.%d", i);
		snprintf(lab, sizeof(lab), "Focus pane %d", i);
		additem(id, lab, "switch pane", 'p', PA_ACT_PANE, i);
	}
	if (tab)
		additem("tab.rename", "Rename tab", "title", 't',
			PA_ACT_TAB, tab->id);

	return pa.n;
}

int
pa_filter(void)
{
	int i, j, best, bi;

	pa.nm = 0;
	if (!pa.view) {
		pa.view = calloc(PA_MAXITEMS, sizeof(int));
		if (!pa.view)
			return -1;
	}
	/* score all items, then emit in descending-score order (stable by label) */
	{
		int used[PA_MAXITEMS];
		for (i = 0; i < pa.n; i++)
			pa.items[i].score = itemscore(&pa.items[i]);
		memset(used, 0, sizeof(used));
		while (pa.nm < pa.n) {
			best = -1; bi = -1;
			for (j = 0; j < pa.n; j++) {
				if (used[j] || pa.items[j].score <= 0)
					continue;
				if (pa.items[j].score > best) {
					best = pa.items[j].score; bi = j;
				}
			}
			if (bi < 0)
				break;
			used[bi] = 1;
			pa.view[pa.nm++] = bi;
		}
	}
	pa.top = 0;
	pa.sel = -1;
	for (i = 0; i < pa.nm; i++) {
		if (actionable(&pa.items[pa.view[i]])) {
			pa.sel = i;
			break;
		}
	}
	return pa.nm;
}

static void
clearquery(void)
{
	pa.query[0] = '\0';
	pa.qlen = 0;
}

static void
openmode(int mode)
{
	pa_build();
	pa.mode = mode;
	pa.sub = PA_LIST;
	pa.picked = -1;
	clearquery();
	pa_filter();
	pa.vis = 1;
	tfulldirt();
	redraw();
}

void
pa_show(void)
{
	if (pa.vis)
		return;
	if (wmmodeget() != WM_OFF)
		return;
	if (!pa.cap) {
		pa.items = calloc(PA_MAXITEMS, sizeof(PAItem));
		if (!pa.items)
			return;
		pa.cap = PA_MAXITEMS;
	}
	openmode(PA_MODE_ACTIONS);
}

void
pa_hide(void)
{
	pa.vis = 0;
	pa.n = 0;
	pa.nm = 0;
	pa.rectvalid = 0;
	tfulldirt();
	redraw();
}

void
pa_toggle(void)
{
	if (pa.vis)
		pa_hide();
	else
		pa_show();
}

int
pavisible(void)
{
	return pa.vis;
}

const PAItem *
pa_view(int *nm, int *sel, int *top)
{
	*nm = pa.nm; *sel = pa.sel; *top = pa.top;
	return pa.items; /* view[] indexes into this */
}

const PAItem *
pa_match(int i)
{
	if (i < 0 || i >= pa.nm)
		return NULL;
	return &pa.items[pa.view[i]];
}

const char *
pa_query(void)
{
	return pa.query;
}

/* called by x.c after computing pixel geometry */
void
pa_setpanel(int px, int py, int pw, int ph, int row0y, int rowh, int rows)
{
	pa.px = px; pa.py = py; pa.pw = pw; pa.ph = ph;
	pa.row0y = row0y; pa.rowh = rowh; pa.shown = rows;
	pa.rectvalid = 1;
}

/* --- dispatch --- */

int
pa_activate(PAItem it)
{
	int i;

	if (!actionable(&it))
		return 1;
	switch (it.action) {
	case PA_ACT_STATIC:
		i = it.target;
		if (i >= 0 && i < (int)(sizeof(actions)/sizeof(actions[0])))
			return actions[i].run ? actions[i].run(&it) : 1;
		return 1;
	case PA_ACT_WS:
		wmactivate(wmactivepane());
		return 1;
	case PA_ACT_PANE:
		/* focus nth leaf */
		{
			WmNode *lv[64];
			int n = wmleaves(lv, 64);
			if (it.target >= 0 && it.target < n)
				wmactivate(lv[it.target]->pane);
		}
		return 1;
	case PA_ACT_TAB:
		return 1;
	default:
		return 1;
	}
}

/* IPC entry: exec a stable action id without opening the UI */
int
pa_exec(const char *id)
{
	PAItem it;
	int i;

	pa_build();
	for (i = 0; i < pa.n; i++) {
		if (!strcmp(pa.items[i].id, id)) {
			it = pa.items[i];
			pa_activate(it);
			return 0;
		}
	}
	return -1;
}

/* --- modifier matching (mirrors x.c match() incl. ignoremod) --- */
int
pamodmatch(unsigned int mask, unsigned int state)
{
	if (mask == 0xffffffffu /* XK_ANY_MOD */)
		return 1;
	return mask == (state & ~xignoremod());
}

/* warn if the configured entry key shadows an existing binding */
void
pa_entrycheck(void)
{
	/* Entry key defaults to 0 (unbound); collision checking against the
	 * shortcuts[] table lives in x.c where that table is visible. */
}

/* --- key handling --- */
/* enter PA_EDIT on the given item index, with a fresh buffer */
static void
pa_edit(int idx)
{
	pa.picked = idx;
	pa.sub = PA_EDIT;
	clearquery();
}

int
pa_key(XKeyEvent *e, KeySym ksym, char *buf, int len)
{
	extern unsigned int pa_entry;
	extern unsigned long pa_entrykey;

	if (!pa.vis) {
		if (pa_entrykey && ksym == (KeySym)pa_entrykey &&
		    pamodmatch(pa_entry, e->state)) {
			pa_show();
			return 1;
		}
		return 0;
	}

	/* palette owns input while visible */
	if (pa.sub == PA_EDIT) {
		if (ksym == XK_Return) {
			pa.query[pa.qlen] = '\0';
			if (pa.qlen > 0 && pa.picked >= 0 && pa.picked < pa.n) {
				PAItem *it = &pa.items[pa.picked];
				if (it->action == PA_ACT_TAB)
					wmtabrename(it->target, pa.query);
				else if (it->action == PA_ACT_WS)
					wmwsrename(it->target, pa.query);
			}
			pa.sub = PA_LIST;
			pa_hide();
			return 1;
		} else if (ksym == XK_Escape) {
			pa.sub = PA_LIST;
			pa.qlen = 0;
			pa.query[0] = '\0';
			pa_filter();
			return 1;
		} else if (ksym == XK_BackSpace) {
			if (pa.qlen) pa.query[--pa.qlen] = '\0';
			pa_filter();
			return 1;
		} else if (len > 0) {
			int i;
			for (i = 0; i < len && pa.qlen < (int)sizeof(pa.query)-1; i++)
				pa.query[pa.qlen++] = buf[i];
			pa.query[pa.qlen] = '\0';
			pa_filter();
			return 1;
		}
		return 1;
	}

	if (ksym == XK_Escape) {
		if (pa.mode == PA_MODE_PICK_KIND || pa.sub == PA_PICK)
			pa.sub = PA_LIST;
		else
			pa_hide();
		return 1;
	}
	if (ksym == XK_Down || ksym == XK_Tab || (ksym == 'j' && (e->state & ControlMask))) {
		if (pa.nm) pa.sel = (pa.sel + 1) % pa.nm;
		return 1;
	}
	if (ksym == XK_Up || ksym == XK_ISO_Left_Tab || (ksym == 'k' && (e->state & ControlMask))) {
		if (pa.nm) pa.sel = (pa.sel - 1 + pa.nm) % pa.nm;
		return 1;
	}
	if (ksym == XK_Return) {
		if (pa.nm == 0 || pa.sel < 0 || pa.sel >= pa.nm)
			return 1;
		if (pa.sub == PA_PICK ||
		    pa.items[pa.view[pa.sel]].action == PA_ACT_TAB ||
		    pa.items[pa.view[pa.sel]].action == PA_ACT_WS) {
			pa_edit(pa.view[pa.sel]);
			return 1;
		}
		if (pa_activate(pa.items[pa.view[pa.sel]]) == 1)
			pa_hide();
		return 1;
	}
	if (ksym == XK_BackSpace) {
		if (pa.qlen) { pa.query[--pa.qlen] = '\0'; pa_filter(); }
		return 1;
	}
	if (len > 0) {
		int i;
		for (i = 0; i < len && pa.qlen < (int)sizeof(pa.query)-1; i++)
			pa.query[pa.qlen++] = buf[i];
		pa.query[pa.qlen] = '\0';
		pa_filter();
		return 1;
	}
	return 1;
}

/* --- mouse --- */
int
pa_click(XButtonEvent *e)
{
	int cx, cy, row;

	if (!pa.vis)
		return 0;
	if (e->button == Button4) { if (pa.top > 0) pa.top--; return 1; }
	if (e->button == Button5) { if (pa.top < pa.nm - 1) pa.top++; return 1; }
	cx = e->x;
	cy = e->y;
	if (!pa.rectvalid || cx < pa.px || cx >= pa.px + pa.pw ||
	    cy < pa.py || cy >= pa.py + pa.ph) {
		pa_hide();
		return 1;
	}
	if (cy < pa.row0y)
		return 1;
	row = pa.top + (cy - pa.row0y) / (pa.rowh ? pa.rowh : 1);
	if (row < 0 || row >= pa.nm)
		return 1;
	if (pa.sub == PA_EDIT)
		return 1;
	pa.sel = row;
	if (pa.sub == PA_PICK ||
	    pa.items[pa.view[row]].action == PA_ACT_TAB ||
	    pa.items[pa.view[row]].action == PA_ACT_WS) {
		pa_edit(pa.view[row]);
		return 1;
	}
	if (pa_activate(pa.items[pa.view[row]]) == 1)
		pa_hide();
	return 1;
}
