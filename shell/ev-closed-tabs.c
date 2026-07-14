/* this file is part of evince, a gnome document viewer
 *
 * Evince is free software; you can redistribute it and/or modify it
 * under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

#include "ev-closed-tabs.h"

struct _EvClosedTab {
	char           *uri;
	EvClosedTabPane pane;
};

struct _EvClosedTabs {
	GQueue entries;
	guint  limit;
};

EvClosedTabs *
ev_closed_tabs_new (guint limit)
{
	EvClosedTabs *tabs;

	g_return_val_if_fail (limit > 0, NULL);

	tabs = g_new0 (EvClosedTabs, 1);
	tabs->limit = limit;

	return tabs;
}

void
ev_closed_tabs_free (EvClosedTabs *tabs)
{
	if (!tabs)
		return;

	g_queue_clear_full (&tabs->entries, (GDestroyNotify) ev_closed_tab_free);
	g_free (tabs);
}

void
ev_closed_tabs_push (EvClosedTabs    *tabs,
	             const char      *uri,
	             EvClosedTabPane  pane)
{
	EvClosedTab *tab;

	g_return_if_fail (tabs != NULL);
	if (!uri || !*uri)
		return;

	tab = g_new0 (EvClosedTab, 1);
	tab->uri = g_strdup (uri);
	tab->pane = pane;
	g_queue_push_head (&tabs->entries, tab);

	while (tabs->entries.length > tabs->limit)
		ev_closed_tab_free (g_queue_pop_tail (&tabs->entries));
}

EvClosedTab *
ev_closed_tabs_pop (EvClosedTabs *tabs)
{
	g_return_val_if_fail (tabs != NULL, NULL);

	return g_queue_pop_head (&tabs->entries);
}

gboolean
ev_closed_tabs_is_empty (EvClosedTabs *tabs)
{
	g_return_val_if_fail (tabs != NULL, TRUE);

	return g_queue_is_empty (&tabs->entries);
}

const char *
ev_closed_tab_get_uri (EvClosedTab *tab)
{
	g_return_val_if_fail (tab != NULL, NULL);

	return tab->uri;
}

EvClosedTabPane
ev_closed_tab_get_pane (EvClosedTab *tab)
{
	g_return_val_if_fail (tab != NULL, EV_CLOSED_TAB_PRIMARY_PANE);

	return tab->pane;
}

void
ev_closed_tab_free (EvClosedTab *tab)
{
	if (!tab)
		return;

	g_free (tab->uri);
	g_free (tab);
}
