/* See LICENSE for license details. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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
	sb.n = 0;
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

/* dispatch the selected item (extended in task 7) */
static void
sb_activate(void)
{
	if (sb.sel < 0 || sb.sel >= sb.n)
		return;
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

/* placeholder implementations completed in later tasks */
int sb_click(XButtonEvent *e) { (void)e; return 0; }
int sb_ai_sessions(void) { return 0; }
