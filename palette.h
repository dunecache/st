/* See LICENSE for license details. */

#ifndef PALETTE_H
#define PALETTE_H

#include <X11/Xlib.h>

#include "st.h"

#define PA_MAXITEMS 256

/* pa_exec() results; the IPC layer maps these to 0/404/403 */
enum {
	PA_EXEC_OK = 0,
	PA_EXEC_NOTFOUND = -1,   /* unknown or non-actionable id */
	PA_EXEC_PROFILE = -2,    /* action excluded by the current profile */
};

/* action kinds, set during fill */
enum {
	PA_ACT_NONE = 0,
	PA_ACT_WS,
	PA_ACT_TAB,
	PA_ACT_PANE,
	PA_ACT_SESSION,
	PA_ACT_HARNESS,
	PA_ACT_STATIC,
};

typedef struct {
	char id[48];        /* stable id for static actions, "<kind>.<n>" dynamic */
	char label[128];    /* primary display / match text */
	char keywords[64];  /* extra match text */
	char kind;          /* 'a' static, 'w' ws, 't' tab, 'p' pane, 's' ai session, 'h' harness */
	int action;         /* PA_ACT_* */
	int target;         /* ws/tab/pane id or pid */
	int target2;        /* second id (e.g. tab within ws) */
	int score;          /* match score */
} PAItem;

int  pa_show(void);
int  pa_hide(void);
int  pa_toggle(void);
int  pavisible(void);
int  pa_key(XKeyEvent *, KeySym, char *, int);
int  pa_click(XButtonEvent *);
int  pa_build(void);
int  pa_filter(void);
int  pa_activate(PAItem it);
int  pa_exec(const char *id);
const PAItem *pa_view(int *nm, int *sel, int *top);
const PAItem *pa_match(int i);   /* i-th matched item, or NULL */
const char *pa_query(void);
void pa_setpanel(int px, int py, int pw, int ph, int row0y, int rowh, int rows);
int  pamodmatch(unsigned int mask, unsigned int state);
void pa_entrycheck(void);
void pa_entrydisable(void);

/* implemented in x.c (pixel geometry + Xft) */
void xpadrawifvisible(void);

#endif /* PALETTE_H */
