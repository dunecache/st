/* See LICENSE for license details. */

#ifndef WM_H
#define WM_H

#include <sys/types.h>

#include "st.h"

typedef struct WmPane WmPane;
typedef struct WmNode WmNode;
typedef struct WmTab WmTab;
typedef struct WmWs WmWs;

struct WmPane {
	Term term;
	Selection sel;
	int cmdfd;
	pid_t pid;
	char rbuf[BUFSIZ];
	int rlen;
	int stale;       /* cols/rows out of date while hidden */
	int exited;      /* child exited */
	char *title;     /* OSC title, or NULL */
	char *cwd;       /* last known cwd, or NULL */
};

struct WmNode {
	WmNode *parent, *a, *b;   /* a/b NULL <=> leaf */
	int split;                /* 0 leaf, 'h', 'v' */
	float ratio;              /* fraction of space given to child a */
	WmPane *pane;             /* non-NULL <=> leaf */
};

typedef struct { int x, y, w, h; } WmRect;

struct WmTab {
	int id;
	char *name;
	WmNode *root;
	WmNode *active;
};

struct WmWs {
	int id;
	char *name;
	char *project;           /* git root or NULL */
	WmTab **tabs;
	int ntab, ctab;
};

/* wm.c API */
void wminit(void);
WmPane *wmactivepane(void);

#endif /* WM_H */
