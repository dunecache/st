/* See LICENSE for license details. */

#ifndef SIDEBAR_H
#define SIDEBAR_H

#include <X11/Xlib.h>

#include "st.h"

#define SB_MAXITEMS 128

/* action kinds for SItem */
enum {
	SB_ACT_NONE = 0,
	SB_ACT_WS,
	SB_ACT_TAB,
	SB_ACT_PANE,
};

typedef struct {
	char kind;        /* 'w' ws, 'p' project, 't' tab, 's' session,
	                     'r' process, 'u' generic status row */
	int id;           /* ws/tab/pane id or pid; -1 => non-actionable */
	int action;       /* SB_ACT_* */
	char label[48];
	char sublabel[64];
} SItem;

void sb_show(void);
void sb_hide(void);
void sb_toggle(void);
int  sb_visible(void);
int  sb_key(XKeyEvent *);
int  sb_click(XButtonEvent *);
int  sb_ai_sessions(void);
const SItem *sb_items(int *n, int *sel, int *top);
void sb_setpanel(int px, int py, int pw, int ph, int row0y, int rowh, int rows);

/* implemented in x.c (pixel geometry + Xft) */
void xsbdrawifvisible(void);

#endif /* SIDEBAR_H */
