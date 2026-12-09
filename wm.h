/* See LICENSE for license details. */

#ifndef WM_H
#define WM_H

#include <sys/types.h>
#include <sys/select.h>

#include <X11/Xlib.h>
#include <X11/keysym.h>

#include "st.h"
#include "session.h"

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
	WmNode *node;    /* owning leaf */
};

struct WmNode {
	WmNode *parent, *a, *b;   /* a/b NULL <=> leaf */
	int split;                /* 0 leaf, 'h', 'v' */
	float ratio;              /* fraction of space given to child a */
	WmPane *pane;             /* non-NULL <=> leaf */
};

typedef struct { int x, y, w, h; } WmRect;

enum { WM_OFF = 0, WM_MENU, WM_RENAME, WM_QUICK };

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
WmTab *wmactivetabp(void);
WmWs *wmactivewsp(void);
void wmfdset(fd_set *, int *, WmPane *);
int wmfdread(fd_set *);
void wmrestorepane(void);
WmPane *wmreapexited(pid_t);
int wmleafcount(void);
int wmkey(XKeyEvent *, KeySym, char *, int);
int wmmodeget(void);
int wmoverlaylines(char **, int *, int *);
void wmtitle(WmPane *, const char *);
const char *wmwsname(void);
const char *wmtabname(void);
typedef struct { const char *name; int maxpanes; int persist; int ipc; int mousefocus; } WmProfile;
int wmflatten(SessionRow **, int *);
int wmrebuild(const SessionRow *, int);
void wmsave(const char *);
void wmrestore(const char *);
void wmrestorelatest(void);
void wmspawnpending(void);
int wmipccommand(char *line, char *out, size_t outsz);
void wmresize(int, int);
void wmcellmetrics(int, int);
void wmsetgap(int);
int wmrects(WmNode *, WmRect, WmRect *, int);
void wmsplit(WmPane *, int);
void wmclose(WmNode *);
void wmratio(WmNode *, float);
void wmequalize(WmTab *);
void wmactivate(WmPane *);
void wmwsactivate(int id);
void wmwsclose(int id);
void wmtabactivate(int ws, int tab);
void wmtabrename(int tabid, const char *name);
void wmwsrename(int wsid, const char *name);
void wmpaneactivate(int paneid);
void wmupdateproject(void);
int wmprofilenow(void);
int wmpaneofpid(int pid);
int wmsessionenabled(void);
const char *wmsessionpath(void);
void wmmkdirp(const char *);
void wmflushsession(void);
int wmsessionpending(void);
double wmflushremain(void);
void wmmarkdirty(void);
void wmsetsessionname(const char *);
WmNode *wmatpoint(int, int);
int wmactiveox(void);
int wmactiveoy(void);
int wmwinwidth(void);
int wmwinheight(void);
int wmleaves(WmNode **, int);

#endif /* WM_H */
