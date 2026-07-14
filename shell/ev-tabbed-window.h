/* this file is part of evince, a gnome document viewer
 *
 * Evince is free software; you can redistribute it and/or modify it
 * under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

#pragma once

#include <adwaita.h>

#include "ev-window.h"

G_BEGIN_DECLS

#define EV_TYPE_TABBED_WINDOW (ev_tabbed_window_get_type ())
G_DECLARE_FINAL_TYPE (EvTabbedWindow, ev_tabbed_window, EV, TABBED_WINDOW, AdwApplicationWindow)

EvTabbedWindow *ev_tabbed_window_new                    (void);

EvWindow       *ev_tabbed_window_open_uri               (EvTabbedWindow *window,
                                                          const char     *uri,
                                                          EvLinkDest     *dest,
                                                          EvWindowRunMode mode,
                                                          const char     *search_string);
gboolean        ev_tabbed_window_reopen_uri             (EvTabbedWindow *window,
                                                          const char     *uri,
                                                          gboolean        secondary_pane);
EvWindow       *ev_tabbed_window_open_document          (EvTabbedWindow *window,
                                                          EvDocument     *document,
                                                          EvLinkDest     *dest,
                                                          EvWindowRunMode mode,
                                                          const char     *search_string);
EvWindow       *ev_tabbed_window_open_recent_view       (EvTabbedWindow *window);
EvWindow       *ev_tabbed_window_new_tab                (EvTabbedWindow *window);
EvWindow       *ev_tabbed_window_open_copy_in_new_tab   (EvTabbedWindow *window,
                                                          EvWindow       *source,
                                                          EvLinkDest     *dest);
gboolean        ev_tabbed_window_open_copy_in_split     (EvTabbedWindow *window,
                                                          EvWindow       *source,
                                                          EvLinkDest     *dest);
gboolean        ev_tabbed_window_is_empty               (EvTabbedWindow *window);

EvWindow       *ev_tabbed_window_get_active_controller  (EvTabbedWindow *window);
EvWindow       *ev_tabbed_window_find_uri               (EvTabbedWindow *window,
                                                          const char     *uri);
gboolean        ev_tabbed_window_focus_controller       (EvTabbedWindow *window,
                                                          EvWindow       *controller);
void            ev_tabbed_window_foreach_tab            (EvTabbedWindow *window,
                                                          GFunc           callback,
                                                          gpointer        user_data);
guint           ev_tabbed_window_get_n_tabs             (EvTabbedWindow *window);

AdwTabView     *ev_tabbed_window_get_primary_view       (EvTabbedWindow *window);
AdwTabView     *ev_tabbed_window_get_secondary_view     (EvTabbedWindow *window);
AdwTabView     *ev_tabbed_window_get_active_view        (EvTabbedWindow *window);

gboolean        ev_tabbed_window_is_split               (EvTabbedWindow *window);
GtkOrientation  ev_tabbed_window_get_split_orientation  (EvTabbedWindow *window);
gboolean        ev_tabbed_window_split_left             (EvTabbedWindow *window);
gboolean        ev_tabbed_window_split_right            (EvTabbedWindow *window);
gboolean        ev_tabbed_window_split_up               (EvTabbedWindow *window);
gboolean        ev_tabbed_window_split_down             (EvTabbedWindow *window);
void            ev_tabbed_window_close_split            (EvTabbedWindow *window);
gboolean        ev_tabbed_window_move_tab_to_other_group(EvTabbedWindow *window);

void            ev_tabbed_window_close_active_tab       (EvTabbedWindow *window);
gboolean        ev_tabbed_window_select_next_tab        (EvTabbedWindow *window);
gboolean        ev_tabbed_window_select_previous_tab    (EvTabbedWindow *window);
void            ev_tabbed_window_set_chrome_visible     (EvTabbedWindow *window,
                                                          gboolean        visible);

G_END_DECLS
