/* See LICENSE for license details. */
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "palette.h"
#include "sidebar.h"
#include "wm.h"

enum { PA_MODE_ACTIONS = 0, PA_MODE_PICK_KIND, PA_MODE_AI_ONLY };
enum { PA_LIST = 0, PA_PICK, PA_EDIT };

static struct {
	int vis;
	int entryblocked;    /* entry key collided at startup; never open by key */
	int sel;
	int n, cap;
	PAItem *items;
	int *view;           /* indices into items after filtering */
	int nm;              /* number of matches */
	int top;             /* first visible match row */
	int shown;           /* rows actually visible (published by x.c) */
	int mode;
	int sub;
	int pickkind;        /* 'w' workspace or 't' tab while picking a rename */
	char query[128];
	int qlen;
	PAItem pickitem;     /* item chosen in PA_PICK, held by value */
	int px, py, pw, ph, row0y, rowh;
	int rectvalid;
} pa;

/* --- action registry (static actions) --- */
typedef int (*PArun)(PAItem *it);
typedef struct { const char *id; const char *label; const char *kw; PArun run; } PAAction;

static void clearquery(void);
static void enter_mode(int mode, int pickkind, int sub);
static void openpick(int kind);

static int
do_newterm(PAItem *it)
{
	(void)it;
	wmsplit(wmactivepane(), 'h');
	return 1;
}
static int
do_splith(PAItem *it)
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
do_closepane(PAItem *it)
{
	WmPane *p = wmactivepane();

	(void)it;
	if (p && p->node && p->node->parent)
		wmclose(p->node);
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
do_ratio(PAItem *it)
{
	static const float steps[] = {
		0.2f, 0.3f, 0.4f, 0.5f, 0.6f, 0.7f, 0.8f
	};
	WmPane *p = wmactivepane();
	WmNode *split;
	int i, n = (int)(sizeof(steps) / sizeof(steps[0]));

	(void)it;
	if (!p || !p->node || !p->node->parent)
		return 1;
	split = p->node->parent;
	for (i = 0; i < n; i++)
		if (split->ratio < steps[i] - 0.001f) {
			wmratioset(split, steps[i]);
			return 1;
		}
	wmratioset(split, steps[0]);
	return 1;
}
static int
do_wsnew(PAItem *it)
{
	(void)it;
	wmwsnew(NULL);
	return 1;
}
static int
do_wsclose(PAItem *it)
{
	WmWs *w = wmactivewsp();

	(void)it;
	if (w)
		wmwsclose(w->id);
	return 1;
}
static int
do_wsrename(PAItem *it)
{
	(void)it;
	openpick('w');
	return 2; /* keep */
}
static int
do_tabrename(PAItem *it)
{
	(void)it;
	openpick('t');
	return 2; /* keep */
}
static int
do_tabnew(PAItem *it)
{
	WmWs *w = wmactivewsp();

	(void)it;
	if (w)
		wmtabnew(w->id, NULL);
	return 1;
}
static int
do_tabclose(PAItem *it)
{
	WmWs *w = wmactivewsp();
	WmTab *t = wmactivetabp();

	(void)it;
	if (w && t)
		wmtabclose(w->id, t->id);
	return 1;
}
static int
do_findai(PAItem *it)
{
	(void)it;
	enter_mode(PA_MODE_AI_ONLY, 0, PA_LIST);
	return 2; /* keep */
}
static int
do_sidebar(PAItem *it)
{
	(void)it;
	/* close the palette first so the overlay arbitration lets the sidebar
	 * open, then keep the palette hidden (return 2) */
	pa_hide();
	sb_toggle();
	return 2; /* keep */
}
static int
do_save(PAItem *it)
{
	(void)it;
	wmsave("default");
	return 1;
}
static int
do_close(PAItem *it)
{
	(void)it;
	return 1;
}

static PAAction actions[] = {
	{ "new.terminal",  "New terminal",          "create shell split", do_newterm },
	{ "split.h",       "Split pane horizontal", "hsplit",             do_splith },
	{ "split.v",       "Split pane vertical",   "vsplit",             do_splitv },
	{ "pane.close",    "Close pane",            "remove kill",        do_closepane },
	{ "pane.equalize", "Equalize panes",        "balance",            do_equalize },
	{ "pane.ratio",    "Resize split ratio",    "layout size",        do_ratio },
	{ "ws.rename",     "Rename workspace",      "name title",         do_wsrename },
	{ "ws.new",        "New workspace",         "create project",     do_wsnew },
	{ "ws.close",      "Close workspace",       "remove kill project", do_wsclose },
	{ "tab.new",       "New tab",               "create shell",       do_tabnew },
	{ "tab.close",     "Close tab",             "remove kill",        do_tabclose },
	{ "tab.rename",    "Rename tab",            "name title",         do_tabrename },
	{ "ai.find",       "Find AI sessions",      "agent harness",      do_findai },
	{ "sidebar.toggle", "Toggle sidebar",       "overlay",            do_sidebar },
	{ "session.save",  "Save session",          "persist snapshot",   do_save },
	{ "palette.close", "Close palette",         "dismiss",            do_close },
};

/* Lite is a cost profile: harness launches and AI session discovery are out. */
static int
paislite(void)
{
	return wmislite();
}

/* Actions that need the palette UI (a pick/edit substate) to be usable. */
static int
paisuiid(const char *id)
{
	if (!id)
		return 0;
	return !strcmp(id, "ws.rename") || !strcmp(id, "tab.rename") ||
		!strcmp(id, "ai.find");
}

/*
 * Ids owned by the gated AI/harness actions. Static ids such as session.save
 * are not affected, so only numeric session.<pid> dynamic ids match that form.
 */
static int
paisaiid(const char *id)
{
	const char *p;

	if (!id)
		return 0;
	if (!strcmp(id, "ai.find"))
		return 1;
	if (!strncmp(id, "harness.", 8))
		return 1;
	if (!strncmp(id, "session.", 8)) {
		p = id + 8;
		return *p && strspn(p, "0123456789") == strlen(p);
	}
	return 0;
}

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
	if (it->kind == 's')
		return it->target2 >= 0; /* only when mapped to a pane */
	return 1;
}

/* allocate the bounded item and view storage on first use */
static int
pa_ensure(void)
{
	if (!pa.items) {
		pa.items = calloc(PA_MAXITEMS, sizeof(PAItem));
		if (!pa.items)
			return -1;
		pa.cap = PA_MAXITEMS;
	}
	if (!pa.view) {
		pa.view = calloc(PA_MAXITEMS, sizeof(int));
		if (!pa.view)
			return -1;
	}
	return 0;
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
	int action, int target, int target2)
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
	it->target2 = target2;
	it->score = 0;
}

static void
add_workspaces(void)
{
	WmWs *ws[64];
	int i, n = wmwslist(ws, 64);

	for (i = 0; i < n; i++) {
		char id[48], lab[128];
		int active = ws[i] == wmactivewsp();

		snprintf(id, sizeof(id), "ws.%d", ws[i]->id);
		snprintf(lab, sizeof(lab), "Workspace: %s%s",
			ws[i]->name ? ws[i]->name : "ws",
			active ? " *" : "");
		additem(id, lab, "switch workspace project", 'w',
			PA_ACT_WS, ws[i]->id, 0);
	}
}

static void
add_tabs(void)
{
	WmWs *ws[64];
	WmTab *tabs[64];
	int nw, n, i, j;

	nw = wmwslist(ws, 64);
	for (i = 0; i < nw; i++) {
		n = wmtablist(ws[i]->id, tabs, 64);
		for (j = 0; j < n; j++) {
			char id[48], lab[128];
			int active = tabs[j] == wmactivetabp();

			snprintf(id, sizeof(id), "tab.%d.%d",
				ws[i]->id, tabs[j]->id);
			snprintf(lab, sizeof(lab), "Tab: %s / %s%s",
				ws[i]->name ? ws[i]->name : "ws",
				tabs[j]->name ? tabs[j]->name : "tab",
				active ? " *" : "");
			additem(id, lab, "switch terminal", 't',
				PA_ACT_TAB, ws[i]->id, tabs[j]->id);
		}
	}
}

static void
add_panes(void)
{
	int i, leaf = wmleafcount();

	for (i = 0; i < leaf; i++) {
		char id[48], lab[64];
		snprintf(id, sizeof(id), "pane.focus.%d", i);
		snprintf(lab, sizeof(lab), "Focus pane %d", i);
		additem(id, lab, "switch pane", 'p', PA_ACT_PANE, i, 0);
	}
}

static void
add_sessions(void)
{
	SbAiSession sess[SB_AI_MAX];
	int i, n = sb_ai_collect(sess, SB_AI_MAX);

	for (i = 0; i < n; i++) {
		char id[48], lab[64], kw[96];
		int pane = wmpaneofpid(sess[i].pid);

		snprintf(id, sizeof(id), "session.%d", sess[i].pid);
		snprintf(lab, sizeof(lab), "AI: %s (%s)",
			sess[i].name, sess[i].status);
		snprintf(kw, sizeof(kw), "agent session pid %d", sess[i].pid);
		additem(id, lab, kw, 's', PA_ACT_SESSION, sess[i].pid, pane);
	}
}

static void
add_harnesses(void)
{
	int i;

	for (i = 0; i < aicharnesscount && i < 32; i++) {
		char id[48], lab[64], kw[96];
		snprintf(id, sizeof(id), "harness.%d", i);
		snprintf(lab, sizeof(lab), "Launch %s", aicharnesses[i][0]);
		snprintf(kw, sizeof(kw), "harness ai agent %s",
			aicharnesses[i][0]);
		additem(id, lab, kw, 'h', PA_ACT_HARNESS, i, 0);
	}
}

/* fill items from the registry and live wm state */
int
pa_build(void)
{
	int i;

	pa.n = 0;
	if (pa_ensure() < 0)
		return 0;

	if (pa.mode == PA_MODE_PICK_KIND) {
		if (pa.pickkind == 't')
			add_tabs();
		else
			add_workspaces();
		return pa.n;
	}

	if (pa.mode == PA_MODE_AI_ONLY) {
		if (!paislite())
			add_sessions();
		if (pa.n == 0)
			additem("ai.none", "No AI sessions found",
				"agent harness", 'u', PA_ACT_NONE, 0, 0);
		return pa.n;
	}

	for (i = 0; i < (int)(sizeof(actions)/sizeof(actions[0])); i++) {
		if (paislite() && paisaiid(actions[i].id))
			continue;
		additem(actions[i].id, actions[i].label, actions[i].kw, 'a',
			PA_ACT_STATIC, i, 0);
	}
	/*
	 * Workspaces and tabs are real switchable lists now, so the palette
	 * lists every workspace and every tab as live rows (#23).
	 */
	add_workspaces();
	add_tabs();
	add_panes();
	if (!paislite()) {
		add_sessions();
		add_harnesses();
	}
	return pa.n;
}

int
pa_filter(void)
{
	int i, j, best, bi;

	pa.nm = 0;
	if (pa_ensure() < 0)
		return -1;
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

/* reset to a fresh mode/substate and rebuild the filtered list */
static void
enter_mode(int mode, int pickkind, int sub)
{
	pa.mode = mode;
	pa.pickkind = pickkind;
	pa.sub = sub;
	memset(&pa.pickitem, 0, sizeof(pa.pickitem));
	clearquery();
	pa_build();
	pa_filter();
	tfulldirt();
	redraw();
}

static void
openmode(int mode)
{
	enter_mode(mode, 0, PA_LIST);
	pa.vis = 1;
}

/* enter the pick stage for a rename, listing the targets of one kind */
static void
openpick(int kind)
{
	enter_mode(PA_MODE_PICK_KIND, kind, PA_PICK);
}

/* keep the selected row inside the visible window and clamp the scroll
 * offset to the list bounds; pa.shown is published by the drawing layer */
static void
scrollinto(void)
{
	int max;

	if (pa.shown > 0) {
		if (pa.sel < pa.top)
			pa.top = pa.sel;
		else if (pa.sel >= pa.top + pa.shown)
			pa.top = pa.sel - pa.shown + 1;
	}
	max = pa.nm - pa.shown;
	if (max < 0)
		max = 0;
	if (pa.top < 0)
		pa.top = 0;
	if (pa.top > max)
		pa.top = max;
}

int
pa_show(void)
{
	if (pa.vis)
		return WM_OVL_OK;
	if (wmoverlaycheck(WM_OVL_PALETTE, WM_OVL_OP_SHOW) != WM_OVL_OK)
		return WM_OVL_BUSY;
	if (pa_ensure() < 0)
		return WM_OVL_FAIL;
	openmode(PA_MODE_ACTIONS);
	return WM_OVL_OK;
}

int
pa_hide(void)
{
	if (!pa.vis)
		return wmoverlaycheck(WM_OVL_PALETTE, WM_OVL_OP_HIDE);
	pa.vis = 0;
	pa.n = 0;
	pa.nm = 0;
	pa.rectvalid = 0;
	tfulldirt();
	redraw();
	return WM_OVL_OK;
}

int
pa_toggle(void)
{
	if (pa.vis)
		return pa_hide();
	return pa_show();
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

	if (paislite() && paisaiid(it.id))
		return 1;
	if (!actionable(&it))
		return 1;
	switch (it.action) {
	case PA_ACT_STATIC:
		i = it.target;
		if (i >= 0 && i < (int)(sizeof(actions)/sizeof(actions[0])))
			return actions[i].run ? actions[i].run(&it) : 1;
		return 1;
	case PA_ACT_WS:
		wmwsactivate(it.target);
		return 1;
	case PA_ACT_TAB:
		wmtabactivateid(it.target, it.target2);
		return 1;
	case PA_ACT_PANE:
		wmpaneactivate(it.target);
		return 1;
	case PA_ACT_SESSION:
		/* re-resolve the pid so the jump stays correct across churn */
		i = wmpaneofpid(it.target);
		if (i >= 0)
			wmpaneactivate(i);
		return i >= 0 ? 1 : 2;
	case PA_ACT_HARNESS:
		if (it.target >= 0 && it.target < aicharnesscount &&
		    aicharnesses[it.target][1])
			wmsplitexec(wmactivepane(), 'h',
				aicharnesses[it.target][1]);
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
	int i, found = 0;

	if (paislite() && paisaiid(id))
		return PA_EXEC_PROFILE;
	if (!id)
		return PA_EXEC_NOTFOUND;
	pa.mode = PA_MODE_ACTIONS;
	pa.pickkind = 0;
	pa.sub = PA_LIST;
	if (pa_build() <= 0)
		return PA_EXEC_NOTFOUND;
	for (i = 0; i < pa.n; i++)
		if (!strcmp(pa.items[i].id, id)) {
			it = pa.items[i];
			found = 1;
			break;
		}
	if (!found || !actionable(&it))
		return PA_EXEC_NOTFOUND;
	/* ids that only make sense once the palette UI is open cannot be exec'd */
	if (paisuiid(it.id))
		return PA_EXEC_NOTFOUND;
	pa_activate(it);
	return PA_EXEC_OK;
}

/* --- modifier matching (mirrors x.c match() incl. ignoremod) --- */
int
pamodmatch(unsigned int mask, unsigned int state)
{
	if (mask == 0xffffffffu /* XK_ANY_MOD */)
		return 1;
	return mask == (state & ~xignoremod());
}

/* disable the entry key after a startup collision (IPC still opens) */
void
pa_entrydisable(void)
{
	pa.entryblocked = 1;
}

/* --- key handling --- */
int
pa_key(XKeyEvent *e, KeySym ksym, char *buf, int len)
{
	extern unsigned int pa_entry;
	extern unsigned long pa_entrykey;

	if (!pa.vis) {
		if (!pa.entryblocked && pa_entrykey &&
		    ksym == (KeySym)pa_entrykey &&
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
			if (pa.qlen > 0) {
				if (pa.pickitem.action == PA_ACT_WS)
					wmwsrename(pa.pickitem.target, pa.query);
				else if (pa.pickitem.action == PA_ACT_TAB)
					wmtabrename(pa.pickitem.target,
						pa.pickitem.target2, pa.query);
			}
			pa_hide();
			return 1;
		} else if (ksym == XK_Escape) {
			pa.sub = PA_PICK;
			clearquery();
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
		if (pa.sub == PA_PICK) {
			enter_mode(PA_MODE_ACTIONS, 0, PA_LIST);
		} else {
			pa_hide();
		}
		return 1;
	}
	if (ksym == XK_Down || ksym == XK_Tab || (ksym == 'j' && (e->state & ControlMask))) {
		if (pa.nm) pa.sel = (pa.sel + 1) % pa.nm;
		scrollinto();
		return 1;
	}
	if (ksym == XK_Up || ksym == XK_ISO_Left_Tab || (ksym == 'k' && (e->state & ControlMask))) {
		if (pa.nm) pa.sel = (pa.sel - 1 + pa.nm) % pa.nm;
		scrollinto();
		return 1;
	}
	if (ksym == XK_Return) {
		if (pa.nm == 0 || pa.sel < 0 || pa.sel >= pa.nm)
			return 1;
		if (pa.sub == PA_PICK) {
			pa.pickitem = pa.items[pa.view[pa.sel]];
			pa.sub = PA_EDIT;
			clearquery();
			pa_filter();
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
	if (e->button == Button4) {
		if (pa.top > 0) pa.top--;
		return 1;
	}
	if (e->button == Button5) {
		int max = pa.nm - pa.shown;
		if (max < 0) max = 0;
		if (pa.top < max) pa.top++;
		return 1;
	}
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
	if (pa.sub == PA_PICK) {
		pa.pickitem = pa.items[pa.view[row]];
		pa.sub = PA_EDIT;
		clearquery();
		pa_filter();
		return 1;
	}
	if (pa_activate(pa.items[pa.view[row]]) == 1)
		pa_hide();
	return 1;
}
