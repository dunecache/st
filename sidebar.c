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

/* placeholder implementations completed in later tasks */
int sb_key(XKeyEvent *e) { (void)e; return 0; }
int sb_click(XButtonEvent *e) { (void)e; return 0; }
int sb_ai_sessions(void) { return 0; }
