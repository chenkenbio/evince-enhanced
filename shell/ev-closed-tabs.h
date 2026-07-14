/* this file is part of evince, a gnome document viewer
 *
 * Evince is free software; you can redistribute it and/or modify it
 * under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

#pragma once

#include <glib.h>

G_BEGIN_DECLS

typedef enum {
	EV_CLOSED_TAB_PRIMARY_PANE,
	EV_CLOSED_TAB_SECONDARY_PANE
} EvClosedTabPane;

typedef struct _EvClosedTab EvClosedTab;
typedef struct _EvClosedTabs EvClosedTabs;

EvClosedTabs   *ev_closed_tabs_new          (guint            limit);
void            ev_closed_tabs_free         (EvClosedTabs    *tabs);
void            ev_closed_tabs_push         (EvClosedTabs    *tabs,
	                                      const char      *uri,
	                                      EvClosedTabPane  pane);
EvClosedTab    *ev_closed_tabs_pop          (EvClosedTabs    *tabs);
gboolean        ev_closed_tabs_is_empty     (EvClosedTabs    *tabs);

const char     *ev_closed_tab_get_uri       (EvClosedTab     *tab);
EvClosedTabPane ev_closed_tab_get_pane      (EvClosedTab     *tab);
void            ev_closed_tab_free          (EvClosedTab     *tab);

G_DEFINE_AUTOPTR_CLEANUP_FUNC (EvClosedTab, ev_closed_tab_free)

G_END_DECLS
