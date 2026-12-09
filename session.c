/* See LICENSE for license details. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <limits.h>

#include "session.h"

#ifdef USE_SQLITE
#include <sqlite3.h>

static sqlite3 *db;

static int
exec(const char *sql)
{
	char *err = NULL;
	if (sqlite3_exec(db, sql, NULL, NULL, &err) != SQLITE_OK) {
		fprintf(stderr, "session: %s\n", err ? err : "sql error");
		sqlite3_free(err);
		return -1;
	}
	return 0;
}

int
session_available(void)
{
	return 1;
}

int
session_open(const char *path)
{
	if (db)
		return 0;
	if (sqlite3_open(path, &db) != SQLITE_OK) {
		fprintf(stderr, "session: cannot open %s: %s\n", path,
			sqlite3_errmsg(db));
		sqlite3_close(db);
		db = NULL;
		return -1;
	}
	exec("PRAGMA foreign_keys=ON;");
	return exec(
		"CREATE TABLE IF NOT EXISTS sessions ("
		  "id INTEGER PRIMARY KEY, name TEXT NOT NULL UNIQUE,"
		  "created_at INTEGER NOT NULL, last_active INTEGER NOT NULL);"
		"CREATE TABLE IF NOT EXISTS workspaces ("
		  "id INTEGER PRIMARY KEY, session_id INTEGER NOT NULL REFERENCES sessions(id) ON DELETE CASCADE,"
		  "pos INTEGER NOT NULL, name TEXT NOT NULL, project TEXT,"
		  "created_at INTEGER NOT NULL, last_active INTEGER NOT NULL);"
		"CREATE TABLE IF NOT EXISTS tabs ("
		  "id INTEGER PRIMARY KEY, workspace_id INTEGER NOT NULL REFERENCES workspaces(id) ON DELETE CASCADE,"
		  "pos INTEGER NOT NULL, name TEXT, active_pane INTEGER, last_active INTEGER NOT NULL);"
		"CREATE TABLE IF NOT EXISTS panes ("
		  "id INTEGER PRIMARY KEY, tab_id INTEGER NOT NULL REFERENCES tabs(id) ON DELETE CASCADE,"
		  "parent INTEGER REFERENCES panes(id) ON DELETE CASCADE,"
		  "slot INTEGER NOT NULL DEFAULT 0, split TEXT NOT NULL DEFAULT 'leaf',"
		  "ratio REAL NOT NULL DEFAULT 0.5, leaf INTEGER NOT NULL DEFAULT 1,"
		  "cwd TEXT, title TEXT, cmd TEXT, last_active INTEGER NOT NULL);"
		"CREATE INDEX IF NOT EXISTS idx_ws_s ON workspaces(session_id);"
		"CREATE INDEX IF NOT EXISTS idx_t_ws ON tabs(workspace_id);"
		"CREATE INDEX IF NOT EXISTS idx_p_tab ON panes(tab_id);");
}

void
session_close(void)
{
	if (db) {
		sqlite3_close(db);
		db = NULL;
	}
}

/* replace an existing saved session with the current tree */
int
session_save(const char *name, const SessionRow *rows, int n)
{
	sqlite3_stmt *sid, *wid, *tid, *pid;
	long long now = (long long)time(NULL);
	long long sessid, wsid, tabid;
	int i, prevws = -1, prevtab = -1;

	if (!db)
		return -1;
	if (exec("BEGIN;") < 0)
		return -1;

	/* delete prior rows for this session name (cascade) */
	sqlite3_prepare_v2(db, "DELETE FROM sessions WHERE name=?1;", -1, &sid, NULL);
	sqlite3_bind_text(sid, 1, name, -1, SQLITE_STATIC);
	sqlite3_step(sid); sqlite3_finalize(sid);

	sqlite3_prepare_v2(db, "INSERT INTO sessions(name,created_at,last_active) VALUES(?1,?2,?2);",
		-1, &sid, NULL);
	sqlite3_bind_text(sid, 1, name, -1, SQLITE_STATIC);
	sqlite3_bind_int64(sid, 2, now);
	sqlite3_step(sid); sqlite3_finalize(sid);
	sessid = sqlite3_last_insert_rowid(db);

	sqlite3_prepare_v2(db, "INSERT INTO workspaces(session_id,pos,name,project,created_at,last_active)"
		" VALUES(?1,?2,?3,?4,?5,?5);", -1, &wid, NULL);
	sqlite3_prepare_v2(db, "INSERT INTO tabs(workspace_id,pos,name,active_pane,last_active)"
		" VALUES(?1,?2,?3,0,?4);", -1, &tid, NULL);
	sqlite3_prepare_v2(db, "INSERT INTO panes(tab_id,parent,slot,split,ratio,leaf,cwd,title,cmd,last_active)"
		" VALUES(?1,?2,?3,?4,?5,?6,?7,?8,?9,?10);", -1, &pid, NULL);

	tabid = 0;
	{
	int idof[4096];
	for (i = 0; i < n && i < 4096; i++)
		idof[i] = 0;
	for (i = 0; i < n; i++) {
		const SessionRow *r = &rows[i];
		if (r->ws != prevws) {
			sqlite3_bind_int64(wid, 1, sessid);
			sqlite3_bind_int(wid, 2, r->ws);
			sqlite3_bind_text(wid, 3, r->wsname ? r->wsname : "ws", -1, SQLITE_STATIC);
			if (r->project) sqlite3_bind_text(wid, 4, r->project, -1, SQLITE_STATIC);
			else sqlite3_bind_null(wid, 4);
			sqlite3_bind_int64(wid, 5, now);
			sqlite3_step(wid); sqlite3_reset(wid);
			wsid = sqlite3_last_insert_rowid(db);
			prevws = r->ws;
			prevtab = -1;
		}
		if (r->ws != prevws || r->tab != prevtab) {
			sqlite3_bind_int64(tid, 1, wsid);
			sqlite3_bind_int(tid, 2, r->tab);
			if (r->tabname) sqlite3_bind_text(tid, 3, r->tabname, -1, SQLITE_STATIC);
			else sqlite3_bind_null(tid, 3);
			sqlite3_bind_int64(tid, 4, now);
			sqlite3_step(tid); sqlite3_reset(tid);
			tabid = sqlite3_last_insert_rowid(db);
			prevtab = r->tab;
		}
		sqlite3_bind_int64(pid, 1, tabid);
		if (r->parent >= 0 && r->parent < 4096 && idof[r->parent])
			sqlite3_bind_int(pid, 2, idof[r->parent]);
		else
			sqlite3_bind_null(pid, 2);
		sqlite3_bind_int(pid, 3, r->slot);
		sqlite3_bind_text(pid, 4,
			r->split == 'v' ? "v" : r->split ? "h" : "leaf",
			-1, SQLITE_STATIC);
		sqlite3_bind_double(pid, 5, r->ratio);
		sqlite3_bind_int(pid, 6, r->leaf);
		if (r->cwd) sqlite3_bind_text(pid, 7, r->cwd, -1, SQLITE_STATIC);
		else sqlite3_bind_null(pid, 7);
		if (r->title) sqlite3_bind_text(pid, 8, r->title, -1, SQLITE_STATIC);
		else sqlite3_bind_null(pid, 8);
		if (r->cmd) sqlite3_bind_text(pid, 9, r->cmd, -1, SQLITE_STATIC);
		else sqlite3_bind_null(pid, 9);
		sqlite3_bind_int64(pid, 10, now);
		sqlite3_step(pid); sqlite3_reset(pid);
		idof[i] = sqlite3_last_insert_rowid(db);
	}
	}
	sqlite3_finalize(wid);
	sqlite3_finalize(tid);
	sqlite3_finalize(pid);
	return exec("COMMIT;") < 0 ? -1 : 0;
}

int
session_restore(const char *name, SessionRow **rows, int *n)
{
	sqlite3_stmt *q;
	const char *sql =
		"SELECT ws.pos, ws.name, ws.project, t.pos, t.name, p.id, p.parent,"
		" p.slot, p.split, p.ratio, p.leaf, p.cwd, p.title, p.cmd"
		" FROM panes p"
		" JOIN tabs t ON t.id = p.tab_id"
		" JOIN workspaces ws ON ws.id = t.workspace_id"
		" JOIN sessions s ON s.id = ws.session_id"
		" WHERE s.name = ?1"
		" ORDER BY ws.pos, t.pos, p.id;";
	int cap = 0, cnt = 0;
	SessionRow *out = NULL;

	if (!db)
		return -1;
	if (sqlite3_prepare_v2(db, sql, -1, &q, NULL) != SQLITE_OK)
		return -1;
	sqlite3_bind_text(q, 1, name, -1, SQLITE_STATIC);
	while (sqlite3_step(q) == SQLITE_ROW) {
		if (cnt >= cap) {
			SessionRow *grown;
			cap = cap ? cap * 2 : 16;
			grown = realloc(out, cap * sizeof(*out));
			if (!grown) {
				int z;
				for (z = 0; z < cnt; z++) {
					free((char *)out[z].wsname);
					free((char *)out[z].project);
					free((char *)out[z].tabname);
					free((char *)out[z].cwd);
					free((char *)out[z].title);
					free((char *)out[z].cmd);
				}
				free(out);
				sqlite3_finalize(q);
				return -1;
			}
			out = grown;
		}
		SessionRow *r = &out[cnt++];
		memset(r, 0, sizeof(*r));
		r->ws = sqlite3_column_int(q, 0);
		r->wsname = strdup((const char *)sqlite3_column_text(q, 1));
		r->project = sqlite3_column_text(q, 2) ? strdup((const char *)sqlite3_column_text(q, 2)) : NULL;
		r->tab = sqlite3_column_int(q, 3);
		r->tabname = sqlite3_column_text(q, 4) ? strdup((const char *)sqlite3_column_text(q, 4)) : NULL;
		r->pane = sqlite3_column_int(q, 5);
		r->parent = sqlite3_column_type(q, 6) == SQLITE_NULL ? -1 : sqlite3_column_int(q, 6);
		r->slot = sqlite3_column_int(q, 7);
		{
			const char *sp = (const char *)sqlite3_column_text(q, 8);
			r->split = (sp && sp[0] == 'v') ? 'v' : (sp && sp[0] == 'h') ? 'h' : 0;
		}
		r->ratio = (float)sqlite3_column_double(q, 9);
		r->leaf = sqlite3_column_int(q, 10);
		r->cwd = sqlite3_column_text(q, 11) ? strdup((const char *)sqlite3_column_text(q, 11)) : NULL;
		r->title = sqlite3_column_text(q, 12) ? strdup((const char *)sqlite3_column_text(q, 12)) : NULL;
		r->cmd = sqlite3_column_text(q, 13) ? strdup((const char *)sqlite3_column_text(q, 13)) : NULL;
	}
	sqlite3_finalize(q);

	/* the tree stores parent as a dense row index, but the query returns
	 * DB autoincrement ids; remap both pane and parent to positions (rows
	 * are ordered so a parent always precedes its children) */
	{
		int *orig = calloc(cnt ? cnt : 1, sizeof(int));
		int i, j;
		if (orig) {
			for (i = 0; i < cnt; i++)
				orig[i] = out[i].pane;
			for (i = 0; i < cnt; i++) {
				int par = out[i].parent;
				out[i].pane = i;
				out[i].parent = -1;
				for (j = 0; j < i && par >= 0; j++)
					if (orig[j] == par)
						out[i].parent = j;
			}
			free(orig);
		}
	}
	*rows = out;
	*n = cnt;
	return cnt > 0 ? 0 : -1;
}

int
session_restorelatest(SessionRow **rows, int *n, char *name, size_t namesz)
{
	sqlite3_stmt *q;
	char nm[256] = "";
	int rc;

	if (!db)
		return -1;
	if (sqlite3_prepare_v2(db, "SELECT name FROM sessions ORDER BY last_active DESC LIMIT 1;",
			-1, &q, NULL) != SQLITE_OK)
		return -1;
	rc = sqlite3_step(q);
	if (rc == SQLITE_ROW)
		snprintf(nm, sizeof(nm), "%s", sqlite3_column_text(q, 0));
	sqlite3_finalize(q);
	if (rc != SQLITE_ROW)
		return -1;
	if (name && namesz)
		snprintf(name, namesz, "%s", nm);
	return session_restore(nm, rows, n);
}

int
session_list(void)
{
	return session_listbuf(NULL, 0);
}

/* append "name\n" for each session, newest first, into buf (bounded and always
 * NUL-terminated); returns the number of bytes the full listing needs, or -1
 * on error */
int
session_listbuf(char *buf, size_t sz)
{
	sqlite3_stmt *q;
	size_t used = 0;
	int rc;

	if (!db)
		return -1;
	if (buf && sz)
		buf[0] = '\0';
	if (sqlite3_prepare_v2(db, "SELECT name,last_active FROM sessions ORDER BY last_active DESC;",
			-1, &q, NULL) != SQLITE_OK)
		return -1;
	while ((rc = sqlite3_step(q)) == SQLITE_ROW) {
		const char *nm = (const char *)sqlite3_column_text(q, 0);
		size_t w;
		if (!nm)
			continue;
		w = strlen(nm) + 1;   /* name plus newline */
		if (buf && sz && used + w < sz) {
			memcpy(buf + used, nm, w - 1);
			buf[used + w - 1] = '\n';
			buf[used + w] = '\0';
		}
		used += w;
	}
	sqlite3_finalize(q);
	return used > INT_MAX ? INT_MAX : (int)used;
}

#else /* !USE_SQLITE */

int  session_available(void) { return 0; }
int  session_open(const char *p) { (void)p; return -1; }
void session_close(void) {}
int  session_save(const char *n, const SessionRow *r, int c) { (void)n;(void)r;(void)c; return -1; }
int  session_restore(const char *n, SessionRow **r, int *c) { (void)n;(void)r;(void)c; return -1; }
int  session_restorelatest(SessionRow **r, int *c, char *nm, size_t nz) { (void)r;(void)c;(void)nm;(void)nz; return -1; }
int  session_list(void) { return 0; }
int  session_listbuf(char *buf, size_t sz) { if (buf && sz) buf[0] = '\0'; return 0; }

#endif
