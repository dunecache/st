/* See LICENSE for license details. */

#ifndef SIDEBAR_H
#define SIDEBAR_H

#include <X11/Xlib.h>

#include "st.h"

#define SB_MAXITEMS 128
#define SB_AI_MAX 64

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

typedef struct {
	int px, py, pw, ph, row0y, rowh, rows;
} SbRect;

typedef struct {
	int pid;
	char name[64];
	char status[32];
} SbAiSession;

/* config (defined in config.h) */
extern unsigned int sb_entry;
extern unsigned long sb_entrykey;
extern int sb_maxitems;
extern int sb_rows;

int  sb_show(void);
int  sb_hide(void);
int  sb_toggle(void);
int  sb_visible(void);
int  sb_key(XKeyEvent *);
int  sb_click(int button, int x, int y);
int  sb_ai_sessions(void);
int  sb_ai_collect(SbAiSession *, int);
const SItem *sb_items(int *n, int *sel, int *top);
void sb_setpanel(SbRect *r);

#endif /* SIDEBAR_H */
