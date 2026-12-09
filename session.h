/* See LICENSE for license details. */

#ifndef SESSION_H
#define SESSION_H

#include <stddef.h>

/* one row of the flattened workspace/tab/pane tree */
typedef struct {
	int ws;            /* workspace pos */
	const char *wsname;
	const char *project;
	int tab;           /* tab pos within ws */
	const char *tabname;
	int pane;          /* pane pos within tab */
	int parent;        /* parent pane pos, -1 for root */
	int slot;          /* 0 = a, 1 = b */
	int split;         /* 0 leaf, 'h', 'v' */
	float ratio;
	int leaf;
	const char *cwd;
	const char *title;
	const char *cmd;
} SessionRow;

int  session_open(const char *path);
void session_close(void);
int  session_save(const char *name, const SessionRow *rows, int n);
int  session_restore(const char *name, SessionRow **rows, int *n);
int  session_restorelatest(SessionRow **rows, int *n, char *name, size_t namesz);
int  session_list(void);
int  session_listbuf(char *buf, size_t sz);
int  session_available(void);

#endif /* SESSION_H */
