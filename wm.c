/* See LICENSE for license details. */
#include <stdio.h>
#include <stdlib.h>

#include "wm.h"

static WmWs *defaultws;

WmPane *
wmactivepane(void)
{
	return defaultws->tabs[defaultws->ctab]->active->pane;
}

void
wminit(void)
{
	defaultws = calloc(1, sizeof(*defaultws));
	if (!defaultws)
		die("wminit: out of memory\n");
	defaultws->id = 1;
	defaultws->name = xstrdup("main");
	defaultws->tabs = calloc(1, sizeof(WmTab *));
	if (!defaultws->tabs)
		die("wminit: out of memory\n");
	defaultws->tabs[0] = calloc(1, sizeof(WmTab));
	if (!defaultws->tabs[0])
		die("wminit: out of memory\n");
	defaultws->tabs[0]->id = 1;
	defaultws->tabs[0]->root = calloc(1, sizeof(WmNode));
	if (!defaultws->tabs[0]->root)
		die("wminit: out of memory\n");
	defaultws->tabs[0]->root->pane = calloc(1, sizeof(WmPane));
	if (!defaultws->tabs[0]->root->pane)
		die("wminit: out of memory\n");
	defaultws->tabs[0]->active = defaultws->tabs[0]->root;
	defaultws->ntab = 1;
	defaultws->ctab = 0;

	stsetpane(defaultws->tabs[0]->root->pane);
}
