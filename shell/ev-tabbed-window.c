/* this file is part of evince, a gnome document viewer
 *
 * Evince is free software; you can redistribute it and/or modify it
 * under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

#include <config.h>

#include <glib/gi18n.h>

#include "ev-application.h"
#include "ev-file-helpers.h"
#include "ev-tabbed-window.h"
#include "ev-toolbar.h"

typedef struct {
	GtkWidget    *box;
	AdwTabBar    *bar;
	AdwHeaderBar *tab_header;
	GtkWidget    *start_action_box;
	GtkWidget    *end_action_box;
	GtkWidget    *start_controls;
	GtkWidget    *end_controls;
	GtkStack     *toolbar_stack;
	AdwTabView   *view;
} EvTabGroup;

typedef struct {
	EvTabbedWindow *shell;
	EvWindow       *controller;
	AdwTabPage     *page;
	EvTabGroup     *group;
	GtkWidget      *page_box;
	GtkWidget      *toolbar;
	GtkWidget      *toolbar_page;
	GtkWidget      *content;
	gulong          title_handler;
	gulong          close_handler;
	gulong          close_cancel_handler;
	guint           close_idle;
	gboolean        close_pending;
	gboolean        close_approved;
	gboolean        batch_close;
	gboolean        controller_prepared;
	gboolean        close_recorded;
} EvTabInfo;

typedef enum {
	EV_SPLIT_LEFT,
	EV_SPLIT_RIGHT,
	EV_SPLIT_UP,
	EV_SPLIT_DOWN
} EvSplitPosition;

struct _EvTabbedWindow {
	AdwApplicationWindow parent_instance;

	GtkWidget  *root_box;
	GtkPaned   *paned;
	EvTabGroup  primary;
	EvTabGroup  secondary;
	EvTabGroup *active_group;
	EvTabGroup *start_group;

	GHashTable *proxy_actions;
	GSimpleActionGroup *tab_actions;
	EvWindow   *proxied_controller;
	AdwTabView *context_view;
	AdwTabPage *context_page;
	GdkSurface *layout_surface;
	gulong      layout_surface_width_handler;
	gulong      proxy_enabled_handler;
	gulong      proxy_state_handler;
	gulong      proxy_added_handler;
	gulong      proxy_removed_handler;

	guint       normalize_idle;
	guint       divider_idle;
	guint       close_batch_idle;
	GQueue      close_batch_pages;
	gboolean    close_batch_active;
	gboolean    split;
	gboolean    disposing;
	gboolean    layout_initialized;
	gboolean    layout_compact;
	gboolean    layout_narrow;
};

G_DEFINE_TYPE (EvTabbedWindow, ev_tabbed_window, ADW_TYPE_APPLICATION_WINDOW)

static const char tab_info_key[] = "ev-tabbed-window-tab-info";
static const char tab_bar_owner_key[] = "ev-tabbed-window-tab-bar-owner";

static void     ev_tabbed_window_set_active_group    (EvTabbedWindow *self,
					              EvTabGroup     *group);
static void     ev_tabbed_window_sync_action_proxies (EvTabbedWindow *self);
static void     ev_tabbed_window_update_shell_actions(EvTabbedWindow *self);
static gboolean ev_tabbed_window_normalize_groups    (gpointer        data);
static void     disconnect_action_proxy_source       (EvTabbedWindow *self);
static EvTabInfo *get_tab_info                       (AdwTabPage     *page);
static void     show_split_tab_chooser                (EvTabbedWindow *self,
		                                       EvSplitPosition position);
static void     tab_setup_menu_cb                     (AdwTabView     *view,
		                                       AdwTabPage     *page,
		                                       EvTabbedWindow *self);
static GMenuModel *create_tab_context_menu            (void);

static AdwTabView *
find_tab_info_view (EvTabInfo *info)
{
	EvTabGroup *groups[2];

	if (!info || !info->shell || !info->page)
		return NULL;

	groups[0] = &info->shell->primary;
	groups[1] = &info->shell->secondary;
	for (guint g = 0; g < G_N_ELEMENTS (groups); g++) {
		if (!groups[g]->view)
			continue;
		for (int i = 0; i < adw_tab_view_get_n_pages (groups[g]->view); i++) {
			if (adw_tab_view_get_nth_page (groups[g]->view, i) == info->page)
				return groups[g]->view;
		}
	}

	return NULL;
}

static void
detach_group_tab_bar (EvTabGroup *group)
{
	if (!group->tab_header)
		return;

	if (g_object_get_data (G_OBJECT (group->tab_header), tab_bar_owner_key) == group) {
		adw_header_bar_set_title_widget (group->tab_header, NULL);
		g_object_set_data (G_OBJECT (group->tab_header), tab_bar_owner_key, NULL);
	}
	group->tab_header = NULL;
}

static void
attach_group_tab_bar (EvTabGroup     *group,
		      AdwHeaderBar *header)
{
	EvTabGroup *old_owner;

	if (group->tab_header == header)
		return;

	detach_group_tab_bar (group);
	old_owner = g_object_get_data (G_OBJECT (header), tab_bar_owner_key);
	if (old_owner && old_owner != group && old_owner->tab_header == header)
		old_owner->tab_header = NULL;

	/* The persistent tab bar carries the outer GtkWindowControls itself. This
	 * avoids AdwHeaderBar balancing the controls with an equally wide blank area
	 * before the drag grip in the opposite split pane. */
	adw_header_bar_set_show_start_title_buttons (header, FALSE);
	adw_header_bar_set_show_end_title_buttons (header, FALSE);
	adw_header_bar_set_title_widget (header, GTK_WIDGET (group->bar));
	g_object_set_data (G_OBJECT (header), tab_bar_owner_key, group);
	group->tab_header = header;
}

static void
sync_tab_title_buttons (EvTabInfo *info)
{
	AdwHeaderBar *header_bar;
	gboolean horizontal_split;
	gboolean at_start;
	gboolean show_start;
	gboolean show_end;
	gboolean fullscreen;

	if (!info || !info->shell || !info->controller)
		return;

	header_bar = ev_window_get_toolbar (info->controller);
	if (!header_bar)
		return;

	at_start = info->group == info->shell->start_group;
	fullscreen = gtk_window_is_fullscreen (GTK_WINDOW (info->shell));
	horizontal_split = info->shell->split &&
	                   gtk_orientable_get_orientation (
		                   GTK_ORIENTABLE (info->shell->paned)) ==
	                   GTK_ORIENTATION_HORIZONTAL;

	/* The selected document header is the physical chrome row. In a horizontal
	 * split, keep title buttons at the two outside edges. Vertically stacked
	 * panes keep both sets on the physical top header. */
	show_start = !fullscreen && (!info->shell->split || at_start);
	show_end = !fullscreen &&
	           (!info->shell->split ||
	            (horizontal_split ? !at_start : at_start));

	/* Built-in title buttons force the title widget to reserve matching space on
	 * the opposite side. Keep them disabled and toggle the equivalent controls
	 * embedded at the physical outer edges of each group's tab bar. */
	adw_header_bar_set_show_start_title_buttons (header_bar, FALSE);
	adw_header_bar_set_show_end_title_buttons (header_bar, FALSE);
	gtk_widget_set_visible (info->group->start_controls, show_start);
	gtk_widget_set_visible (info->group->end_controls, show_end);
}

static void
sync_all_title_buttons (EvTabbedWindow *self)
{
	EvTabGroup *groups[] = { &self->primary, &self->secondary };

	for (guint g = 0; g < G_N_ELEMENTS (groups); g++) {
		for (int i = 0; i < adw_tab_view_get_n_pages (groups[g]->view); i++)
			sync_tab_title_buttons (
				get_tab_info (adw_tab_view_get_nth_page (groups[g]->view, i)));
	}
}

static gboolean
use_compact_toolbars (EvTabbedWindow *self)
{
	int width;

	if (!self->split ||
	    gtk_orientable_get_orientation (GTK_ORIENTABLE (self->paned)) !=
	    GTK_ORIENTATION_HORIZONTAL)
		return FALSE;

	width = self->layout_surface ? gdk_surface_get_width (self->layout_surface) :
	        gtk_widget_get_width (GTK_WIDGET (self->paned));
	/* Two complete document headers need roughly 1,550 logical pixels with
	 * the current GNOME metrics. Below that, retain the core tab/actions and
	 * hide controls which already have keyboard equivalents. */
	return width < 1560;
}

static gboolean
use_narrow_toolbars (EvTabbedWindow *self)
{
	int width = self->layout_surface ? gdk_surface_get_width (self->layout_surface) :
	            gtk_widget_get_width (GTK_WIDGET (self->paned));

	return width < 960;
}

static void
sync_toolbar_layout (EvTabbedWindow *self)
{
	EvTabGroup *groups[] = { &self->primary, &self->secondary };
	gboolean compact = use_compact_toolbars (self);
	gboolean narrow = use_narrow_toolbars (self);

	if (self->layout_initialized &&
	    self->layout_compact == compact && self->layout_narrow == narrow)
		return;
	self->layout_initialized = TRUE;
	self->layout_compact = compact;
	self->layout_narrow = narrow;

	for (guint g = 0; g < G_N_ELEMENTS (groups); g++) {
		for (int i = 0; i < adw_tab_view_get_n_pages (groups[g]->view); i++) {
			EvTabInfo *info = get_tab_info (
				adw_tab_view_get_nth_page (groups[g]->view, i));

			if (info && EV_IS_TOOLBAR (info->toolbar)) {
				ev_toolbar_set_compact (EV_TOOLBAR (info->toolbar), compact);
				ev_toolbar_set_narrow (EV_TOOLBAR (info->toolbar), narrow);
			}
		}
	}
}

static void
layout_surface_width_changed_cb (GdkSurface     *surface,
				 GParamSpec     *pspec,
				 EvTabbedWindow *self)
{
	(void) surface;
	(void) pspec;

	if (!self->disposing)
		sync_toolbar_layout (self);
}

static void
window_realize_cb (GtkWidget      *widget,
		   EvTabbedWindow *self)
{
	GdkSurface *surface = gtk_native_get_surface (GTK_NATIVE (widget));

	if (!surface || self->layout_surface == surface)
		return;

	self->layout_surface = surface;
	self->layout_surface_width_handler =
		g_signal_connect (surface, "notify::width",
		                  G_CALLBACK (layout_surface_width_changed_cb), self);
	self->layout_initialized = FALSE;
	sync_toolbar_layout (self);
}

static void
window_unrealize_cb (GtkWidget      *widget,
		     EvTabbedWindow *self)
{
	(void) widget;

	if (self->layout_surface && self->layout_surface_width_handler)
		g_signal_handler_disconnect (self->layout_surface,
		                             self->layout_surface_width_handler);
	self->layout_surface_width_handler = 0;
	self->layout_surface = NULL;
}

static void
fullscreened_changed_cb (GObject        *object,
			 GParamSpec     *pspec,
			 EvTabbedWindow *self)
{
	(void) object;
	(void) pspec;

	/* Fullscreen transitions are asynchronous on Wayland.  Re-evaluate the
	 * outer title buttons when the compositor confirms either transition so a
	 * tab close during fullscreen cannot leave them permanently hidden. */
	sync_all_title_buttons (self);
	ev_tabbed_window_update_shell_actions (self);
}

static void
tab_info_prepare_controller_for_dispose (EvTabInfo *info)
{
	if (info->controller_prepared || !info->controller)
		return;
	info->controller_prepared = TRUE;

	ev_window_leave_host_mode (info->controller, TRUE);

	/* EvWindow's GtkBuilder template owns these widgets logically. Put the
	 * detached tree back before destroying the hidden controller so GTK can
	 * disconnect template signals and dispose children in its normal order. */
	if (info->toolbar && info->content) {
		GtkWidget *parent = gtk_widget_get_parent (info->toolbar);

		g_object_ref (info->toolbar);
		if (parent == info->toolbar_page)
			adw_bin_set_child (ADW_BIN (info->toolbar_page), NULL);
		else if (parent == info->page_box)
			gtk_box_remove (GTK_BOX (info->page_box), info->toolbar);
		gtk_box_prepend (GTK_BOX (info->content), info->toolbar);
		g_object_unref (info->toolbar);
	}
	if (info->content && gtk_widget_get_parent (info->content) == info->page_box) {
		g_object_ref (info->content);
		gtk_box_remove (GTK_BOX (info->page_box), info->content);
		adw_application_window_set_content (ADW_APPLICATION_WINDOW (info->controller),
		                                    info->content);
		g_object_unref (info->content);
	}

}

static EvTabInfo *
get_tab_info (AdwTabPage *page)
{
	return page ? g_object_get_data (G_OBJECT (page), tab_info_key) : NULL;
}

static EvTabInfo *
get_selected_info (EvTabGroup *group)
{
	return get_tab_info (adw_tab_view_get_selected_page (group->view));
}

static EvTabInfo *
find_info_by_controller (EvTabbedWindow *self,
			 EvWindow       *controller)
{
	EvTabGroup *groups[] = { &self->primary, &self->secondary };

	for (guint g = 0; g < G_N_ELEMENTS (groups); g++) {
		for (int i = 0; i < adw_tab_view_get_n_pages (groups[g]->view); i++) {
			EvTabInfo *info = get_tab_info (
				adw_tab_view_get_nth_page (groups[g]->view, i));

			if (info && info->controller == controller)
				return info;
		}
	}

	return NULL;
}

static void
sync_group_toolbar (EvTabGroup *group)
{
	EvTabInfo *info = get_selected_info (group);
	AdwHeaderBar *header;

	if (!info || info->controller_prepared || !info->toolbar_page ||
	    gtk_widget_get_parent (info->toolbar_page) !=
	    GTK_WIDGET (group->toolbar_stack)) {
		detach_group_tab_bar (group);
		gtk_widget_set_visible (GTK_WIDGET (group->toolbar_stack), FALSE);
		return;
	}

	header = ev_window_get_toolbar (info->controller);
	if (!header) {
		detach_group_tab_bar (group);
		gtk_widget_set_visible (GTK_WIDGET (group->toolbar_stack), FALSE);
		return;
	}
	attach_group_tab_bar (group, header);
	gtk_stack_set_visible_child (group->toolbar_stack, info->toolbar_page);
	gtk_widget_set_visible (GTK_WIDGET (group->toolbar_stack), TRUE);
}

static void
move_toolbar_page_to_group (EvTabInfo  *info,
	                    EvTabGroup *group)
{
	GtkWidget *parent;

	if (!info->toolbar_page)
		return;

	parent = gtk_widget_get_parent (info->toolbar_page);
	if (parent == GTK_WIDGET (group->toolbar_stack))
		return;

	/* EvTabInfo keeps a strong reference to the wrapper, so removing it from
	 * one stack cannot destroy the active toolbar during a pane or window
	 * transfer.  The AdwTabBar itself never moves and remains a stable DND
	 * source for the whole group lifetime. */
	if (GTK_IS_STACK (parent))
		gtk_stack_remove (GTK_STACK (parent), info->toolbar_page);
	else if (parent) {
		g_warning ("Unexpected parent while moving a tab toolbar");
		return;
	}

	gtk_stack_add_child (group->toolbar_stack, info->toolbar_page);
}

static EvTabGroup *
get_other_group (EvTabbedWindow *self,
		 EvTabGroup     *group)
{
	return group == &self->primary ? &self->secondary : &self->primary;
}

static void
transfer_page_to_group (AdwTabView *source,
	                AdwTabPage *page,
	                AdwTabView *destination)
{
	int position;

	position = adw_tab_page_get_pinned (page) ?
	           adw_tab_view_get_n_pinned_pages (destination) :
	           adw_tab_view_get_n_pages (destination);
	adw_tab_view_transfer_page (source, page, destination, position);
}

static void
set_start_group (EvTabbedWindow *self,
		 EvTabGroup     *start_group)
{
	EvTabGroup *end_group;

	if (self->start_group == start_group)
		return;

	end_group = get_other_group (self, start_group);
	self->start_group = start_group;
	g_object_ref (start_group->box);
	g_object_ref (end_group->box);
	gtk_paned_set_start_child (self->paned, NULL);
	gtk_paned_set_end_child (self->paned, NULL);
	gtk_paned_set_start_child (self->paned, start_group->box);
	gtk_paned_set_end_child (self->paned, end_group->box);
	g_object_unref (start_group->box);
	g_object_unref (end_group->box);
}

static guint
get_total_pages (EvTabbedWindow *self)
{
	return adw_tab_view_get_n_pages (self->primary.view) +
	       adw_tab_view_get_n_pages (self->secondary.view);
}

static void
clear_close_batch (EvTabbedWindow *self)
{
	g_queue_clear_full (&self->close_batch_pages, g_object_unref);
	self->close_batch_active = FALSE;
}

static void
add_page_to_close_batch (EvTabbedWindow *self,
	                 AdwTabPage     *page)
{
	g_queue_push_tail (&self->close_batch_pages, g_object_ref (page));
}

static gboolean
close_next_tab_in_batch (gpointer data)
{
	EvTabbedWindow *self = data;

	self->close_batch_idle = 0;
	if (!self->close_batch_active || self->disposing)
		return G_SOURCE_REMOVE;

	while (!g_queue_is_empty (&self->close_batch_pages)) {
		g_autoptr(AdwTabPage) page = g_queue_pop_head (&self->close_batch_pages);
		EvTabInfo *info = get_tab_info (page);
		AdwTabView *view = info ? find_tab_info_view (info) : NULL;

		if (!info || !view)
			continue;

		/* The detach callback advances the batch only after this page has
		 * actually closed. This keeps controller confirmation dialogs strictly
		 * serialized. */
		info->batch_close = TRUE;
		adw_tab_view_close_page (view, page);
		return G_SOURCE_REMOVE;
	}

	clear_close_batch (self);
	return G_SOURCE_REMOVE;
}

static void
queue_close_next_tab_in_batch (EvTabbedWindow *self)
{
	if (!self->close_batch_idle && self->close_batch_active && !self->disposing) {
		self->close_batch_idle =
			g_idle_add_full (G_PRIORITY_DEFAULT_IDLE,
			                 close_next_tab_in_batch,
			                 g_object_ref (self),
			                 g_object_unref);
	}
}

static gboolean
uris_equal (const char *a,
	    const char *b)
{
	g_autoptr(GFile) file_a = NULL;
	g_autoptr(GFile) file_b = NULL;

	if (!a || !b)
		return a == b;
	if (g_strcmp0 (a, b) == 0)
		return TRUE;

	file_a = g_file_new_for_uri (a);
	file_b = g_file_new_for_uri (b);
	return g_file_equal (file_a, file_b);
}

static void
tab_title_changed_cb (EvWindow  *controller,
		      GParamSpec *pspec,
		      EvTabInfo  *info)
{
	const char *title;
	const char *uri;

	if (!info->page)
		return;

	title = ev_window_get_title (controller);
	uri = ev_window_get_uri (controller);
	adw_tab_page_set_title (info->page,
	                        title && *title ? title : _("Recent Documents"));
	adw_tab_page_set_tooltip (info->page, uri && *uri ? uri : title);

	if (info->shell &&
	    controller == ev_tabbed_window_get_active_controller (info->shell))
		gtk_window_set_title (GTK_WINDOW (info->shell), title ? title : _("Evince Enhanced"));
	if (info->shell)
		ev_tabbed_window_update_shell_actions (info->shell);
}

static void
remember_closed_tab (EvTabInfo *info)
{
	const char *uri;

	if (info->close_recorded || !info->shell || !info->controller)
		return;

	uri = ev_window_get_uri (info->controller);
	if (!uri)
		return;

	ev_application_record_closed_tab (
		EV_APP, uri, info->group == &info->shell->secondary);
	info->close_recorded = TRUE;
}

static gboolean
finish_tab_close_idle (gpointer data)
{
	EvTabInfo *info = data;
	AdwTabView *view;

	info->close_idle = 0;
	if (!info->shell || !info->page || info->shell->disposing)
		return G_SOURCE_REMOVE;

	view = find_tab_info_view (info);
	if (!view) {
		/* A page has no owner while libadwaita is moving it between tab views.
		 * Retry at a low rate instead of completing an asynchronous close against
		 * the stale source view. tab_info_free() cancels this source if the page
		 * disappears before the transfer completes. */
		info->close_idle = g_timeout_add_full (G_PRIORITY_DEFAULT, 50,
		                                       finish_tab_close_idle, info, NULL);
		return G_SOURCE_REMOVE;
	}

	if (info->close_pending) {
		/* Complete the original AdwTabView request after synchronous
		 * controller approval. */
		info->close_pending = FALSE;
		remember_closed_tab (info);
		tab_info_prepare_controller_for_dispose (info);
		adw_tab_view_close_page_finish (view, info->page, TRUE);
	} else {
		/* A save/print confirmation approved after the original request was
		 * rejected, so submit one fresh request that bypasses the controller. */
		info->close_approved = TRUE;
		adw_tab_view_close_page (view, info->page);
	}

	return G_SOURCE_REMOVE;
}

static void
controller_close_requested_cb (EvWindow  *controller,
			       EvTabInfo *info)
{
	if (info->close_idle || !info->shell)
		return;

	info->close_idle = g_idle_add_full (G_PRIORITY_HIGH_IDLE,
	                                    finish_tab_close_idle,
	                                    info, NULL);
}

static void
controller_close_cancelled_cb (EvWindow  *controller,
			       EvTabInfo *info)
{
	if (!info->batch_close || !info->shell)
		return;

	info->batch_close = FALSE;
	clear_close_batch (info->shell);
}

static void
tab_info_free (EvTabInfo *info)
{
	if (info->close_idle)
		g_source_remove (info->close_idle);
	if (info->toolbar_page) {
		GtkWidget *parent = gtk_widget_get_parent (info->toolbar_page);

		if (GTK_IS_STACK (parent))
			gtk_stack_remove (GTK_STACK (parent), info->toolbar_page);
	}

	if (info->controller) {
		if (info->shell &&
		    info->shell->proxied_controller == info->controller)
			disconnect_action_proxy_source (info->shell);

		if (info->title_handler)
			g_signal_handler_disconnect (info->controller, info->title_handler);
		if (info->close_handler)
			g_signal_handler_disconnect (info->controller, info->close_handler);
		if (info->close_cancel_handler)
			g_signal_handler_disconnect (info->controller,
			                             info->close_cancel_handler);

		ev_window_set_host_window (info->controller, NULL);
		gtk_window_destroy (GTK_WINDOW (info->controller));
		g_clear_object (&info->controller);
	}
	info->toolbar = NULL;
	g_clear_object (&info->toolbar_page);

	g_free (info);
}

static gboolean
tab_close_page_cb (AdwTabView     *view,
		   AdwTabPage     *page,
		   EvTabbedWindow *self)
{
	EvTabInfo *info = get_tab_info (page);

	if (!info)
		return FALSE;

	if (info->close_approved) {
		info->close_approved = FALSE;
		remember_closed_tab (info);
		tab_info_prepare_controller_for_dispose (info);
		adw_tab_view_close_page_finish (view, page, TRUE);
		return TRUE;
	}

	if (info->close_pending)
		return TRUE;

	info->close_pending = TRUE;
	if (!ev_window_request_close (info->controller)) {
		/* A confirmation dialog owns the controller request.  Reject the
		 * AdwTabView request now so cancelling never leaves the tab stuck.
		 * Approval later emits close-requested and submits a fresh, approved
		 * Adw close request. */
		info->close_pending = FALSE;
		adw_tab_view_close_page_finish (view, page, FALSE);
	}

	return TRUE;
}

static void
queue_group_normalization (EvTabbedWindow *self)
{
	if (!self->normalize_idle && !self->disposing) {
		self->normalize_idle = g_idle_add_full (G_PRIORITY_DEFAULT_IDLE,
		                                        ev_tabbed_window_normalize_groups,
		                                        g_object_ref (self),
		                                        g_object_unref);
	}
}

static void
tab_transfer_changed_cb (AdwTabView     *view,
			 GParamSpec     *pspec,
			 EvTabbedWindow *self)
{
	(void) pspec;
	if (self->disposing)
		return;

	/* AdwTabView detaches a page as soon as a tab drag starts and only
	 * attaches it again when the drop finishes.  Normalize empty groups after
	 * that transaction, otherwise dragging the last tab out can destroy its
	 * source window (and the active drag) before create-window is emitted. */
	if (!adw_tab_view_get_is_transferring_page (view))
		queue_group_normalization (self);
}

static void
tab_page_attached_cb (AdwTabView     *view,
		      AdwTabPage     *page,
		      int             position,
		      EvTabbedWindow *self)
{
	EvTabInfo *info = get_tab_info (page);

	if (self->disposing)
		return;
	if (!info)
		return;

	info->shell = self;
	info->group = view == self->primary.view ? &self->primary : &self->secondary;
	gtk_widget_insert_action_group (info->page_box, "tabs",
	                                G_ACTION_GROUP (self->tab_actions));
	if (info->toolbar_page) {
		gtk_widget_insert_action_group (info->toolbar_page, "tabs",
		                                G_ACTION_GROUP (self->tab_actions));
		move_toolbar_page_to_group (info, info->group);
	}
	ev_window_set_host_window (info->controller, GTK_WINDOW (self));
	if (EV_IS_TOOLBAR (info->toolbar))
		ev_toolbar_set_compact (EV_TOOLBAR (info->toolbar),
		                        use_compact_toolbars (self));
	if (EV_IS_TOOLBAR (info->toolbar))
		ev_toolbar_set_narrow (EV_TOOLBAR (info->toolbar),
		                       use_narrow_toolbars (self));
	if (ev_window_get_toolbar (info->controller))
		gtk_widget_set_visible (
			GTK_WIDGET (ev_window_get_toolbar (info->controller)),
			gtk_widget_get_visible (GTK_WIDGET (info->group->bar)));
	sync_group_toolbar (info->group);
	sync_tab_title_buttons (info);
	tab_title_changed_cb (info->controller, NULL, info);
	ev_tabbed_window_update_shell_actions (self);
}

static void
tab_page_detached_cb (AdwTabView     *view,
		      AdwTabPage     *page,
		      int             position,
		      EvTabbedWindow *self)
{
	EvTabInfo *info = get_tab_info (page);
	gboolean continue_close_batch =
		info && info->batch_close && self->close_batch_active;

	if (self->disposing)
		return;
	if (info) {
		info->batch_close = FALSE;
		ev_window_leave_host_mode (info->controller, FALSE);
	}
	sync_group_toolbar (view == self->primary.view ?
	                    &self->primary : &self->secondary);
	queue_group_normalization (self);
	ev_tabbed_window_update_shell_actions (self);
	if (continue_close_batch)
		queue_close_next_tab_in_batch (self);
}

static void
selected_page_changed_cb (AdwTabView     *view,
		          GParamSpec     *pspec,
		          EvTabbedWindow *self)
{
	EvTabGroup *group;

	if (self->disposing)
		return;
	group = view == self->primary.view ? &self->primary : &self->secondary;
	sync_group_toolbar (group);
	if (adw_tab_view_get_selected_page (view))
		ev_tabbed_window_set_active_group (self, group);
	else if (group == self->active_group) {
		/* Drop signal connections before the selected page releases its
		 * controller. Group normalization will select the surviving pane. */
		ev_tabbed_window_sync_action_proxies (self);
		ev_tabbed_window_update_shell_actions (self);
	}
}

static void
group_focus_enter_cb (GtkEventControllerFocus *controller,
		      EvTabbedWindow         *self)
{
	EvTabGroup *group = g_object_get_data (G_OBJECT (controller), "ev-tab-group");

	if (group && adw_tab_view_get_n_pages (group->view) > 0)
		ev_tabbed_window_set_active_group (self, group);
}

static void
group_pressed_cb (GtkGestureClick *gesture,
		  int              n_press,
		  double           x,
		  double           y,
		  EvTabbedWindow  *self)
{
	EvTabGroup *group = g_object_get_data (G_OBJECT (gesture), "ev-tab-group");

	if (group && adw_tab_view_get_n_pages (group->view) > 0)
		ev_tabbed_window_set_active_group (self, group);
}

static gboolean
group_scroll_cb (GtkEventControllerScroll *controller,
		 double                    dx,
		 double                    dy,
		 EvTabbedWindow          *self)
{
	EvTabGroup *group = g_object_get_data (G_OBJECT (controller), "ev-tab-group");

	if (group && group != self->active_group &&
	    adw_tab_view_get_n_pages (group->view) > 0)
		ev_tabbed_window_set_active_group (self, group);

	return FALSE;
}

static gboolean
group_drop_cb (GtkDropTarget  *target,
	       const GValue   *value,
	       double          x,
	       double          y,
	       EvTabbedWindow *self)
{
	EvTabGroup *group = g_object_get_data (G_OBJECT (target), "ev-tab-group");
	GdkFileList *file_list;
	GSList *files;
	gboolean opened = FALSE;

	(void) x;
	(void) y;

	if (!group || self->disposing ||
	    !G_VALUE_HOLDS (value, GDK_TYPE_FILE_LIST))
		return FALSE;

	file_list = g_value_get_boxed (value);
	if (!file_list)
		return FALSE;

	files = gdk_file_list_get_files (file_list);
	if (!files)
		return FALSE;

	/* A drop is an explicit pane target. Activate it before opening so the
	 * first file can reuse an empty tab there and additional files become tabs
	 * in the same split pane. */
	for (GSList *l = files; l; l = l->next) {
		g_autofree char *uri = g_file_get_uri (G_FILE (l->data));

		if (!uri)
			continue;
		/* Opening an already-loaded URI can focus a tab in the other pane.
		 * Reassert the drop target for every subsequent new document. */
		ev_tabbed_window_set_active_group (self, group);
		if (ev_tabbed_window_open_uri (self, uri, NULL,
		                               EV_WINDOW_MODE_NORMAL, NULL))
			opened = TRUE;
	}
	g_slist_free (files);

	if (opened)
		gtk_window_present (GTK_WINDOW (self));

	return opened;
}

static GMenuModel *
create_tab_context_menu (void)
{
	GMenu *menu = g_menu_new ();
	GMenu *section = g_menu_new ();

	g_menu_append (section, _("Close Tab"), "tabs.tab-close");
	g_menu_append (section, _("Close Other Tabs"), "tabs.tab-close-others");
	g_menu_append (section, _("Close Tabs to the Right"),
	               "tabs.tab-close-right");
	g_menu_append_section (menu, NULL, G_MENU_MODEL (section));
	g_object_unref (section);

	section = g_menu_new ();
	g_menu_append (section, _("Move to Other Pane"), "tabs.tab-move-other");
	g_menu_append (section, _("Move to New Window"),
	               "tabs.tab-move-new-window");
	g_menu_append_section (menu, NULL, G_MENU_MODEL (section));
	g_object_unref (section);

	section = g_menu_new ();
	g_menu_append (section, _("Pin Tab"), "tabs.tab-pin");
	g_menu_append (section, _("Copy File Location"),
	               "tabs.tab-copy-location");
	g_menu_append_section (menu, NULL, G_MENU_MODEL (section));
	g_object_unref (section);

	return G_MENU_MODEL (menu);
}

static void
init_tab_group (EvTabbedWindow *self,
		EvTabGroup     *group)
{
	g_autoptr(GMenuModel) context_menu = NULL;
	GtkEventController *controller;
	GtkGesture *gesture;
	GtkWidget *drag_handle;
	GtkWidget *drag_icon;
	GtkWidget *new_tab_button;

	group->box = gtk_box_new (GTK_ORIENTATION_VERTICAL, 0);
	group->bar = g_object_ref_sink (ADW_TAB_BAR (adw_tab_bar_new ()));
	group->toolbar_stack = GTK_STACK (gtk_stack_new ());
	group->view = ADW_TAB_VIEW (adw_tab_view_new ());
	gtk_widget_insert_action_group (GTK_WIDGET (group->bar), "tabs",
	                                G_ACTION_GROUP (self->tab_actions));
	gtk_widget_insert_action_group (GTK_WIDGET (group->view), "tabs",
	                                G_ACTION_GROUP (self->tab_actions));
	/* Tab-view shortcuts are global capture shortcuts.  With two mapped views
	 * they can target the wrong pane, so the window-level tab actions are the
	 * single authoritative shortcut handler. */
	adw_tab_view_set_shortcuts (group->view, ADW_TAB_VIEW_SHORTCUT_NONE);
	context_menu = create_tab_context_menu ();
	adw_tab_view_set_menu_model (group->view, context_menu);

	adw_tab_bar_set_view (group->bar, group->view);
	adw_tab_bar_set_autohide (group->bar, FALSE);
	adw_tab_bar_set_expand_tabs (group->bar, FALSE);
	gtk_widget_set_hexpand (GTK_WIDGET (group->bar), TRUE);
	gtk_widget_set_hexpand (GTK_WIDGET (group->toolbar_stack), TRUE);
	gtk_widget_set_vexpand (GTK_WIDGET (group->toolbar_stack), FALSE);
	gtk_stack_set_transition_type (group->toolbar_stack,
	                               GTK_STACK_TRANSITION_TYPE_NONE);
	gtk_stack_set_hhomogeneous (group->toolbar_stack, FALSE);
	/* Password/recent tabs intentionally have a shorter function surface.
	 * Size the stack to its selected page so a hidden function row never leaves
	 * a blank strip below the title bar. */
	gtk_stack_set_vhomogeneous (group->toolbar_stack, FALSE);
	gtk_widget_set_visible (GTK_WIDGET (group->toolbar_stack), FALSE);

	/* Keep a compact Wayland window-drag target immediately beside the first
	 * tab, without reserving decorative space before the six-dot grip. */
	group->start_action_box = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 0);
	drag_handle = gtk_window_handle_new ();
	drag_icon = gtk_image_new_from_icon_name ("list-drag-handle-symbolic");
	gtk_widget_set_margin_start (drag_icon, 0);
	gtk_widget_set_margin_end (drag_icon, 2);
	gtk_widget_set_margin_top (drag_icon, 3);
	gtk_widget_set_margin_bottom (drag_icon, 3);
	gtk_widget_add_css_class (drag_handle, "ev-tab-drag-handle");
	gtk_widget_add_css_class (drag_icon, "dim-label");
	gtk_widget_set_tooltip_text (drag_handle, _("Drag window"));
	gtk_accessible_update_property (GTK_ACCESSIBLE (drag_handle),
	                                GTK_ACCESSIBLE_PROPERTY_LABEL,
	                                _("Drag window"), -1);
	gtk_window_handle_set_child (GTK_WINDOW_HANDLE (drag_handle), drag_icon);
	gtk_box_append (GTK_BOX (group->start_action_box), drag_handle);
	adw_tab_bar_set_start_action_widget (group->bar, group->start_action_box);

	group->end_action_box = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 0);
	new_tab_button = gtk_button_new_from_icon_name ("tab-new-symbolic");
	gtk_actionable_set_action_name (GTK_ACTIONABLE (new_tab_button),
	                                "tabs.new-tab");
	gtk_widget_add_css_class (new_tab_button, "flat");
	gtk_widget_set_tooltip_text (new_tab_button, _("New Tab"));
	gtk_accessible_update_property (GTK_ACCESSIBLE (new_tab_button),
	                                GTK_ACCESSIBLE_PROPERTY_LABEL,
	                                _("New Tab"), -1);
	gtk_box_append (GTK_BOX (group->end_action_box), new_tab_button);
	adw_tab_bar_set_end_action_widget (group->bar, group->end_action_box);

	gtk_widget_set_vexpand (GTK_WIDGET (group->view), TRUE);
	gtk_widget_set_hexpand (GTK_WIDGET (group->view), TRUE);
	gtk_box_append (GTK_BOX (group->box), GTK_WIDGET (group->toolbar_stack));
	gtk_box_append (GTK_BOX (group->box), GTK_WIDGET (group->view));

	g_signal_connect (group->view, "close-page",
	                  G_CALLBACK (tab_close_page_cb), self);
	g_signal_connect (group->view, "page-attached",
	                  G_CALLBACK (tab_page_attached_cb), self);
	g_signal_connect (group->view, "page-detached",
	                  G_CALLBACK (tab_page_detached_cb), self);
	g_signal_connect (group->view, "notify::selected-page",
	                  G_CALLBACK (selected_page_changed_cb), self);
	g_signal_connect (group->view, "notify::is-transferring-page",
	                  G_CALLBACK (tab_transfer_changed_cb), self);
	g_signal_connect (group->view, "setup-menu",
	                  G_CALLBACK (tab_setup_menu_cb), self);

	controller = gtk_event_controller_focus_new ();
	g_object_set_data (G_OBJECT (controller), "ev-tab-group", group);
	g_signal_connect (controller, "enter", G_CALLBACK (group_focus_enter_cb), self);
	gtk_widget_add_controller (group->box, controller);

	gesture = gtk_gesture_click_new ();
	gtk_gesture_single_set_button (GTK_GESTURE_SINGLE (gesture), 0);
	g_object_set_data (G_OBJECT (gesture), "ev-tab-group", group);
	g_signal_connect (gesture, "pressed", G_CALLBACK (group_pressed_cb), self);
	gtk_widget_add_controller (group->box, GTK_EVENT_CONTROLLER (gesture));

	controller = gtk_event_controller_scroll_new (GTK_EVENT_CONTROLLER_SCROLL_BOTH_AXES);
	gtk_event_controller_set_propagation_phase (controller, GTK_PHASE_CAPTURE);
	g_object_set_data (G_OBJECT (controller), "ev-tab-group", group);
	g_signal_connect (controller, "scroll", G_CALLBACK (group_scroll_cb), self);
	gtk_widget_add_controller (group->box, controller);

	controller = GTK_EVENT_CONTROLLER (
		gtk_drop_target_new (GDK_TYPE_FILE_LIST, GDK_ACTION_COPY));
	g_object_set_data (G_OBJECT (controller), "ev-tab-group", group);
	g_signal_connect (controller, "drop", G_CALLBACK (group_drop_cb), self);
	gtk_widget_add_controller (group->box, controller);
}

static void
proxy_action_activate_cb (GSimpleAction *action,
		          GVariant      *parameter,
		          EvTabbedWindow *self)
{
	EvWindow *controller = ev_tabbed_window_get_active_controller (self);

	if (controller)
		g_action_group_activate_action (G_ACTION_GROUP (controller),
		                                g_action_get_name (G_ACTION (action)),
		                                parameter);
}

static void
proxy_action_change_state_cb (GSimpleAction *action,
		              GVariant      *state,
		              EvTabbedWindow *self)
{
	EvWindow *controller = ev_tabbed_window_get_active_controller (self);

	if (controller)
		g_action_group_change_action_state (G_ACTION_GROUP (controller),
		                                    g_action_get_name (G_ACTION (action)),
		                                    state);
}

static void
ensure_proxy_action (EvTabbedWindow *self,
		     const char     *name)
{
	EvWindow *controller = ev_tabbed_window_get_active_controller (self);
	const GVariantType *parameter_type;
	g_autoptr(GVariant) state = NULL;
	GSimpleAction *action;

	if (!controller || g_hash_table_contains (self->proxy_actions, name) ||
	    g_action_map_lookup_action (G_ACTION_MAP (self), name))
		return;

	parameter_type = g_action_group_get_action_parameter_type (G_ACTION_GROUP (controller), name);
	state = g_action_group_get_action_state (G_ACTION_GROUP (controller), name);
	if (state)
		action = g_simple_action_new_stateful (name, parameter_type, state);
	else
		action = g_simple_action_new (name, parameter_type);

	g_signal_connect (action, "activate", G_CALLBACK (proxy_action_activate_cb), self);
	if (state)
		g_signal_connect (action, "change-state",
		                  G_CALLBACK (proxy_action_change_state_cb), self);
	g_action_map_add_action (G_ACTION_MAP (self), G_ACTION (action));
	g_hash_table_add (self->proxy_actions, g_strdup (name));
	g_object_unref (action);
}

static void
sync_one_proxy_action (EvTabbedWindow *self,
		       const char     *name)
{
	EvWindow *controller = ev_tabbed_window_get_active_controller (self);
	GAction *proxy;
	gboolean enabled = FALSE;
	g_autoptr(GVariant) state = NULL;

	if (!g_hash_table_contains (self->proxy_actions, name))
		return;

	proxy = g_action_map_lookup_action (G_ACTION_MAP (self), name);
	if (!proxy)
		return;

	if (controller &&
	    g_action_group_has_action (G_ACTION_GROUP (controller), name)) {
		enabled = g_action_group_get_action_enabled (G_ACTION_GROUP (controller), name);
		state = g_action_group_get_action_state (G_ACTION_GROUP (controller), name);
	}
	if (self->split &&
	    (g_str_equal (name, "fullscreen") || g_str_equal (name, "presentation")))
		enabled = FALSE;

	g_simple_action_set_enabled (G_SIMPLE_ACTION (proxy), enabled);
	if (state)
		g_simple_action_set_state (G_SIMPLE_ACTION (proxy), state);
}

static void
proxied_action_enabled_changed_cb (GActionGroup    *group,
		                   const char      *name,
		                   gboolean         enabled,
		                   EvTabbedWindow *self)
{
	sync_one_proxy_action (self, name);
}

static void
proxied_action_state_changed_cb (GActionGroup    *group,
		                 const char      *name,
		                 GVariant        *state,
		                 EvTabbedWindow *self)
{
	sync_one_proxy_action (self, name);
}

static void
proxied_action_added_cb (GActionGroup    *group,
		         const char      *name,
		         EvTabbedWindow *self)
{
	ensure_proxy_action (self, name);
	sync_one_proxy_action (self, name);
}

static void
proxied_action_removed_cb (GActionGroup    *group,
		           const char      *name,
		           EvTabbedWindow *self)
{
	sync_one_proxy_action (self, name);
}

static void
disconnect_action_proxy_source (EvTabbedWindow *self)
{
	if (!self->proxied_controller)
		return;

	g_clear_signal_handler (&self->proxy_enabled_handler, self->proxied_controller);
	g_clear_signal_handler (&self->proxy_state_handler, self->proxied_controller);
	g_clear_signal_handler (&self->proxy_added_handler, self->proxied_controller);
	g_clear_signal_handler (&self->proxy_removed_handler, self->proxied_controller);
	self->proxied_controller = NULL;
}

static void
ev_tabbed_window_sync_action_proxies (EvTabbedWindow *self)
{
	EvWindow *controller = ev_tabbed_window_get_active_controller (self);
	GHashTableIter iter;
	gpointer key;

	if (controller != self->proxied_controller) {
		g_auto(GStrv) actions = NULL;

		disconnect_action_proxy_source (self);
		self->proxied_controller = controller;

		if (controller) {
			actions = g_action_group_list_actions (G_ACTION_GROUP (controller));
			for (guint i = 0; actions[i]; i++)
				ensure_proxy_action (self, actions[i]);

			self->proxy_enabled_handler =
				g_signal_connect (controller, "action-enabled-changed",
				                  G_CALLBACK (proxied_action_enabled_changed_cb), self);
			self->proxy_state_handler =
				g_signal_connect (controller, "action-state-changed",
				                  G_CALLBACK (proxied_action_state_changed_cb), self);
			self->proxy_added_handler =
				g_signal_connect (controller, "action-added",
				                  G_CALLBACK (proxied_action_added_cb), self);
			self->proxy_removed_handler =
				g_signal_connect (controller, "action-removed",
				                  G_CALLBACK (proxied_action_removed_cb), self);
		}
	}

	g_hash_table_iter_init (&iter, self->proxy_actions);
	while (g_hash_table_iter_next (&iter, &key, NULL))
		sync_one_proxy_action (self, key);
}

static void
set_shell_action_enabled (EvTabbedWindow *self,
		          const char     *name,
		          gboolean        enabled)
{
	GAction *action = g_action_map_lookup_action (G_ACTION_MAP (self), name);
	GAction *tab_action = self->tab_actions ?
		g_action_map_lookup_action (G_ACTION_MAP (self->tab_actions), name) : NULL;

	if (action)
		g_simple_action_set_enabled (G_SIMPLE_ACTION (action), enabled);
	if (tab_action)
		g_simple_action_set_enabled (G_SIMPLE_ACTION (tab_action), enabled);
}

static void
ev_tabbed_window_update_shell_actions (EvTabbedWindow *self)
{
	EvTabInfo *active = get_selected_info (self->active_group);
	EvTabGroup *other = get_other_group (self, self->active_group);
	guint n_tabs = get_total_pages (self);
	gboolean can_split = (n_tabs > 1 ||
	                      (active && ev_window_has_document (active->controller))) &&
	                     !gtk_window_is_fullscreen (GTK_WINDOW (self));

	set_shell_action_enabled (self, "close", active != NULL);
	set_shell_action_enabled (self, "close-tab", active != NULL);
	set_shell_action_enabled (self, "next-tab", n_tabs > 1);
	set_shell_action_enabled (self, "previous-tab", n_tabs > 1);
	set_shell_action_enabled (self, "split-left", can_split);
	set_shell_action_enabled (self, "split-right", can_split);
	set_shell_action_enabled (self, "split-up", can_split);
	set_shell_action_enabled (self, "split-down", can_split);
	set_shell_action_enabled (self, "split-with-right",
	                          !self->split && n_tabs > 1);
	set_shell_action_enabled (self, "split-with-down",
	                          !self->split && n_tabs > 1);
	set_shell_action_enabled (self, "close-split", self->split);
	set_shell_action_enabled (self, "focus-other-pane",
	                          self->split &&
	                          adw_tab_view_get_selected_page (other->view) != NULL);
	set_shell_action_enabled (self, "move-tab-other",
	                          self->split && active != NULL &&
	                          adw_tab_view_get_n_pages (other->view) > 0);
	set_shell_action_enabled (self, "fullscreen", !self->split && active != NULL);
	set_shell_action_enabled (self, "presentation", !self->split && active != NULL);
}

static void
ev_tabbed_window_set_active_group (EvTabbedWindow *self,
		                   EvTabGroup     *group)
{
	EvTabInfo *info;
	EvWindow *previous;
	const char *title;

	if (!group || adw_tab_view_get_n_pages (group->view) == 0)
		return;

	info = get_selected_info (group);
	previous = self->proxied_controller;
	if (previous && (!info || previous != info->controller))
		ev_window_leave_host_mode (previous, FALSE);

	self->active_group = group;
	title = info ? ev_window_get_title (info->controller) : NULL;
	gtk_window_set_title (GTK_WINDOW (self), title ? title : _("Evince Enhanced"));

	sync_group_toolbar (group);
	sync_all_title_buttons (self);
	ev_tabbed_window_sync_action_proxies (self);
	ev_tabbed_window_update_shell_actions (self);
}

static gboolean
set_initial_divider_idle (gpointer data)
{
	EvTabbedWindow *self = data;
	int size;

	self->divider_idle = 0;
	if (!self->split)
		return G_SOURCE_REMOVE;

	if (gtk_orientable_get_orientation (GTK_ORIENTABLE (self->paned)) ==
	    GTK_ORIENTATION_HORIZONTAL)
		size = gtk_widget_get_width (GTK_WIDGET (self->paned));
	else
		size = gtk_widget_get_height (GTK_WIDGET (self->paned));

	if (size > 1)
		gtk_paned_set_position (self->paned, size / 2);

	return G_SOURCE_REMOVE;
}

static void
queue_initial_divider (EvTabbedWindow *self)
{
	if (self->divider_idle)
		g_source_remove (self->divider_idle);

	self->divider_idle = g_idle_add_full (G_PRIORITY_DEFAULT_IDLE,
	                                      set_initial_divider_idle,
	                                      g_object_ref (self),
	                                      g_object_unref);
}

static gboolean
ev_tabbed_window_normalize_groups (gpointer data)
{
	EvTabbedWindow *self = data;
	guint primary_pages;
	guint secondary_pages;

	self->normalize_idle = 0;
	if (self->disposing)
		return G_SOURCE_REMOVE;
	if (adw_tab_view_get_is_transferring_page (self->primary.view) ||
	    adw_tab_view_get_is_transferring_page (self->secondary.view))
		return G_SOURCE_REMOVE;

	primary_pages = adw_tab_view_get_n_pages (self->primary.view);
	secondary_pages = adw_tab_view_get_n_pages (self->secondary.view);

	if (primary_pages == 0 && secondary_pages > 0) {
		while (adw_tab_view_get_n_pages (self->secondary.view) > 0) {
			AdwTabPage *page = adw_tab_view_get_nth_page (self->secondary.view, 0);

			transfer_page_to_group (self->secondary.view, page,
			                        self->primary.view);
		}
		primary_pages = adw_tab_view_get_n_pages (self->primary.view);
		secondary_pages = 0;
	}

	if (secondary_pages == 0) {
		self->split = FALSE;
		set_start_group (self, &self->primary);
		gtk_widget_set_visible (self->secondary.box, FALSE);
		self->active_group = &self->primary;
		sync_toolbar_layout (self);
	}

	if (primary_pages == 0 && secondary_pages == 0) {
		gtk_window_destroy (GTK_WINDOW (self));
		return G_SOURCE_REMOVE;
	}

	sync_all_title_buttons (self);
	ev_tabbed_window_set_active_group (self, self->active_group);
	return G_SOURCE_REMOVE;
}

static EvTabInfo *
append_controller (EvTabbedWindow *self,
		   EvTabGroup     *group,
		   EvWindow       *controller)
{
	EvTabInfo *info;
	GtkWidget *page_box;
	GtkWidget *toolbar;
	GtkWidget *toolbar_page;
	GtkWidget *content;
	gboolean controller_was_floating;
	gboolean toolbar_page_was_floating;

	info = g_new0 (EvTabInfo, 1);
	info->shell = self;
	info->group = group;
	controller_was_floating = g_object_is_floating (controller);
	info->controller = g_object_ref_sink (controller);
	if (!controller_was_floating)
		g_object_unref (controller);

	ev_window_set_host_window (controller, GTK_WINDOW (self));
	toolbar = ev_window_detach_toolbar (controller);
	content = ev_window_detach_content (controller);
	if (!content) {
		g_warning ("Failed to detach EvWindow content for a tab");
		g_clear_object (&toolbar);
		tab_info_free (info);
		return NULL;
	}

	page_box = gtk_box_new (GTK_ORIENTATION_VERTICAL, 0);
	info->page_box = page_box;
	info->toolbar = toolbar;
	info->content = content;
	if (EV_IS_TOOLBAR (toolbar))
		ev_toolbar_set_compact (EV_TOOLBAR (toolbar),
		                        use_compact_toolbars (self));
	if (EV_IS_TOOLBAR (toolbar))
		ev_toolbar_set_narrow (EV_TOOLBAR (toolbar),
		                       use_narrow_toolbars (self));
	g_object_set_data (G_OBJECT (page_box), "ev-window-controller", controller);
	/* Pointer-driven controls inside each visible pane must address that
	 * pane's controller even before the shell's active-group gesture runs.
	 * Keyboard accelerators continue to use the shell's active proxies. */
	gtk_widget_insert_action_group (page_box, "win", G_ACTION_GROUP (controller));
	gtk_widget_insert_action_group (page_box, "tabs",
	                                G_ACTION_GROUP (self->tab_actions));
	if (toolbar) {
		toolbar_page = adw_bin_new ();
		toolbar_page_was_floating = g_object_is_floating (toolbar_page);
		info->toolbar_page = g_object_ref_sink (toolbar_page);
		if (!toolbar_page_was_floating)
			g_object_unref (toolbar_page);
		g_object_set_data (G_OBJECT (toolbar_page),
		                   "ev-window-controller", controller);
		gtk_widget_insert_action_group (toolbar_page, "win",
		                                G_ACTION_GROUP (controller));
		gtk_widget_insert_action_group (toolbar_page, "tabs",
		                                G_ACTION_GROUP (self->tab_actions));
		adw_bin_set_child (ADW_BIN (toolbar_page), toolbar);
		g_object_unref (toolbar);
		move_toolbar_page_to_group (info, group);
	}
	gtk_widget_set_vexpand (content, TRUE);
	gtk_box_append (GTK_BOX (page_box), content);
	g_object_unref (content);

	info->page = adw_tab_view_append (group->view, page_box);
	g_object_set_data_full (G_OBJECT (info->page), tab_info_key,
	                        info, (GDestroyNotify) tab_info_free);
	info->title_handler = g_signal_connect (controller, "notify::title",
	                                        G_CALLBACK (tab_title_changed_cb), info);
	info->close_handler = g_signal_connect (controller, "close-requested",
	                                        G_CALLBACK (controller_close_requested_cb), info);
	info->close_cancel_handler =
		g_signal_connect (controller, "close-cancelled",
		                  G_CALLBACK (controller_close_cancelled_cb), info);
	sync_tab_title_buttons (info);
	tab_title_changed_cb (controller, NULL, info);

	adw_tab_view_set_selected_page (group->view, info->page);
	ev_tabbed_window_set_active_group (self, group);

	return info;
}

static EvTabbedWindow *
ev_tabbed_window_new_empty (void)
{
	return g_object_new (EV_TYPE_TABBED_WINDOW,
	                     "application", g_application_get_default (),
	                     "show-menubar", FALSE,
	                     NULL);
}

static AdwTabView *
tab_create_window_cb (AdwTabView     *view,
		      EvTabbedWindow *self)
{
	EvTabbedWindow *new_window = ev_tabbed_window_new_empty ();
	int width = gtk_widget_get_width (GTK_WIDGET (self));
	int height = gtk_widget_get_height (GTK_WIDGET (self));

	gtk_window_set_default_size (GTK_WINDOW (new_window),
	                             width > 0 ? width : 900,
	                             height > 0 ? height : 700);
	gtk_window_present (GTK_WINDOW (new_window));

	return new_window->primary.view;
}

static EvTabInfo *
get_context_tab_info (EvTabbedWindow *self)
{
	EvTabInfo *info = get_tab_info (self->context_page);

	if (!info || find_tab_info_view (info) != self->context_view)
		return NULL;

	return info;
}

static void
set_context_action_enabled (EvTabbedWindow *self,
	                    const char     *name,
	                    gboolean        enabled)
{
	GAction *action = g_action_map_lookup_action (
		G_ACTION_MAP (self->tab_actions), name);

	if (action)
		g_simple_action_set_enabled (G_SIMPLE_ACTION (action), enabled);
}

static void
tab_setup_menu_cb (AdwTabView     *view,
	           AdwTabPage     *page,
	           EvTabbedWindow *self)
{
	GAction *pin_action;
	EvTabInfo *info;
	const char *uri;
	int position;
	gboolean can_close_others = FALSE;
	gboolean can_close_right = FALSE;

	if (!page) {
		if (self->context_view == view) {
			self->context_view = NULL;
			g_clear_object (&self->context_page);
		}
		return;
	}

	self->context_view = view;
	g_set_object (&self->context_page, page);
	info = get_context_tab_info (self);
	position = adw_tab_view_get_page_position (view, page);
	uri = info ? ev_window_get_uri (info->controller) : NULL;

	for (int i = 0; i < adw_tab_view_get_n_pages (view); i++) {
		AdwTabPage *candidate = adw_tab_view_get_nth_page (view, i);

		if (candidate == page || adw_tab_page_get_pinned (candidate))
			continue;
		can_close_others = TRUE;
		if (i > position)
			can_close_right = TRUE;
	}

	set_context_action_enabled (self, "tab-close",
	                            info != NULL && !self->close_batch_active);
	set_context_action_enabled (self, "tab-close-others",
	                            can_close_others && !self->close_batch_active);
	set_context_action_enabled (self, "tab-close-right",
	                            can_close_right && !self->close_batch_active);
	set_context_action_enabled (self, "tab-move-other",
	                            info != NULL && self->split);
	set_context_action_enabled (self, "tab-move-new-window",
	                            info != NULL && get_total_pages (self) > 1);
	set_context_action_enabled (self, "tab-pin", info != NULL);
	set_context_action_enabled (self, "tab-copy-location",
	                            uri != NULL && ev_file_is_local_uri (uri));

	pin_action = g_action_map_lookup_action (
		G_ACTION_MAP (self->tab_actions), "tab-pin");
	if (pin_action && info)
		g_simple_action_set_state (
			G_SIMPLE_ACTION (pin_action),
			g_variant_new_boolean (adw_tab_page_get_pinned (page)));
}

static void
start_context_close_batch (EvTabbedWindow *self,
	                   gboolean        after_only)
{
	EvTabInfo *target = get_context_tab_info (self);
	int position;

	if (!target || self->close_batch_active)
		return;

	position = adw_tab_view_get_page_position (self->context_view,
	                                           target->page);
	for (int i = 0; i < adw_tab_view_get_n_pages (self->context_view); i++) {
		AdwTabPage *page = adw_tab_view_get_nth_page (self->context_view, i);

		if (page == target->page || adw_tab_page_get_pinned (page) ||
		    (after_only && i <= position))
			continue;
		add_page_to_close_batch (self, page);
	}

	if (g_queue_is_empty (&self->close_batch_pages))
		return;
	self->close_batch_active = TRUE;
	queue_close_next_tab_in_batch (self);
}

static void
action_tab_close_cb (GSimpleAction *action,
	             GVariant      *parameter,
	             gpointer       user_data)
{
	EvTabbedWindow *self = EV_TABBED_WINDOW (user_data);
	EvTabInfo *info = get_context_tab_info (self);

	if (info && !self->close_batch_active)
		adw_tab_view_close_page (self->context_view, info->page);
}

static void
action_tab_close_others_cb (GSimpleAction *action,
	                    GVariant      *parameter,
	                    gpointer       user_data)
{
	start_context_close_batch (EV_TABBED_WINDOW (user_data), FALSE);
}

static void
action_tab_close_right_cb (GSimpleAction *action,
	                   GVariant      *parameter,
	                   gpointer       user_data)
{
	start_context_close_batch (EV_TABBED_WINDOW (user_data), TRUE);
}

static void
action_tab_move_other_cb (GSimpleAction *action,
	                  GVariant      *parameter,
	                  gpointer       user_data)
{
	EvTabbedWindow *self = EV_TABBED_WINDOW (user_data);
	EvTabInfo *info = get_context_tab_info (self);
	EvTabGroup *other;

	if (!info || !self->split)
		return;

	other = get_other_group (self, info->group);
	transfer_page_to_group (info->group->view, info->page, other->view);
	adw_tab_view_set_selected_page (other->view, info->page);
	ev_tabbed_window_set_active_group (self, other);
}

static void
action_tab_move_new_window_cb (GSimpleAction *action,
	                       GVariant      *parameter,
	                       gpointer       user_data)
{
	EvTabbedWindow *self = EV_TABBED_WINDOW (user_data);
	EvTabInfo *info = get_context_tab_info (self);
	AdwTabView *new_view;

	if (!info || get_total_pages (self) <= 1)
		return;

	new_view = tab_create_window_cb (self->context_view, self);
	transfer_page_to_group (self->context_view, info->page, new_view);
	adw_tab_view_set_selected_page (new_view, info->page);
	if (info->shell)
		ev_tabbed_window_focus_controller (info->shell, info->controller);
}

static void
action_tab_pin_change_state_cb (GSimpleAction *action,
	                        GVariant      *state,
	                        gpointer       user_data)
{
	EvTabbedWindow *self = EV_TABBED_WINDOW (user_data);
	EvTabInfo *info = get_context_tab_info (self);

	if (!info)
		return;

	adw_tab_view_set_page_pinned (self->context_view, info->page,
	                              g_variant_get_boolean (state));
	g_simple_action_set_state (action, state);
}

static void
action_tab_copy_location_cb (GSimpleAction *action,
	                     GVariant      *parameter,
	                     gpointer       user_data)
{
	EvTabbedWindow *self = EV_TABBED_WINDOW (user_data);
	EvTabInfo *info = get_context_tab_info (self);
	g_autoptr(GFile) file = NULL;
	g_autofree char *location = NULL;
	const char *uri;

	if (!info)
		return;
	uri = ev_window_get_uri (info->controller);
	if (!ev_file_is_local_uri (uri))
		return;

	file = g_file_new_for_uri (uri);
	location = g_file_get_path (file);
	if (!location)
		location = g_strdup (uri);
	gdk_clipboard_set_text (
		gtk_widget_get_clipboard (GTK_WIDGET (self)), location);
}

static const GActionEntry tab_context_actions[] = {
	{ "tab-close", action_tab_close_cb },
	{ "tab-close-others", action_tab_close_others_cb },
	{ "tab-close-right", action_tab_close_right_cb },
	{ "tab-move-other", action_tab_move_other_cb },
	{ "tab-move-new-window", action_tab_move_new_window_cb },
	{ "tab-pin", NULL, NULL, "false", action_tab_pin_change_state_cb },
	{ "tab-copy-location", action_tab_copy_location_cb },
};

static void
action_new_tab_cb (GSimpleAction  *action,
		   GVariant       *parameter,
		   gpointer        user_data)
{
	EvTabbedWindow *self = EV_TABBED_WINDOW (user_data);

	if (!gtk_window_is_fullscreen (GTK_WINDOW (self)))
		ev_tabbed_window_new_tab (self);
}

static void
action_close_tab_cb (GSimpleAction  *action,
		     GVariant       *parameter,
		     gpointer        user_data)
{
	EvTabbedWindow *self = EV_TABBED_WINDOW (user_data);

	ev_tabbed_window_close_active_tab (self);
}

static void
action_close_window_cb (GSimpleAction  *action,
		        GVariant       *parameter,
		        gpointer        user_data)
{
	EvTabbedWindow *self = EV_TABBED_WINDOW (user_data);
	EvTabGroup *groups[] = { &self->primary, &self->secondary };

	if (self->close_batch_active)
		return;

	for (guint g = 0; g < G_N_ELEMENTS (groups); g++) {
		for (int i = 0; i < adw_tab_view_get_n_pages (groups[g]->view); i++)
			add_page_to_close_batch (
				self, adw_tab_view_get_nth_page (groups[g]->view, i));
	}

	/* Advance only after each tab has detached. If a controller needs an
	 * asynchronous save/print decision, approval resumes the batch and
	 * cancellation stops it. */
	self->close_batch_active = TRUE;
	queue_close_next_tab_in_batch (self);
}

static gboolean
window_close_request_cb (EvTabbedWindow *self)
{
	action_close_window_cb (NULL, NULL, self);
	return TRUE;
}

static void
action_next_tab_cb (GSimpleAction  *action,
		    GVariant       *parameter,
		    gpointer        user_data)
{
	EvTabbedWindow *self = EV_TABBED_WINDOW (user_data);

	ev_tabbed_window_select_next_tab (self);
}

static void
action_previous_tab_cb (GSimpleAction  *action,
		        GVariant       *parameter,
		        gpointer        user_data)
{
	EvTabbedWindow *self = EV_TABBED_WINDOW (user_data);

	ev_tabbed_window_select_previous_tab (self);
}

static void
action_split_left_cb (GSimpleAction  *action,
		      GVariant       *parameter,
		      gpointer        user_data)
{
	EvTabbedWindow *self = EV_TABBED_WINDOW (user_data);

	ev_tabbed_window_split_left (self);
}

static void
action_split_right_cb (GSimpleAction  *action,
		       GVariant       *parameter,
		       gpointer        user_data)
{
	EvTabbedWindow *self = EV_TABBED_WINDOW (user_data);

	ev_tabbed_window_split_right (self);
}

static void
action_split_up_cb (GSimpleAction  *action,
		    GVariant       *parameter,
		    gpointer        user_data)
{
	EvTabbedWindow *self = EV_TABBED_WINDOW (user_data);

	ev_tabbed_window_split_up (self);
}

static void
action_split_down_cb (GSimpleAction  *action,
		      GVariant       *parameter,
		      gpointer        user_data)
{
	EvTabbedWindow *self = EV_TABBED_WINDOW (user_data);

	ev_tabbed_window_split_down (self);
}

static void
action_split_with_right_cb (GSimpleAction *action,
	                    GVariant      *parameter,
	                    gpointer       user_data)
{
	show_split_tab_chooser (EV_TABBED_WINDOW (user_data), EV_SPLIT_RIGHT);
}

static void
action_split_with_down_cb (GSimpleAction *action,
	                   GVariant      *parameter,
	                   gpointer       user_data)
{
	show_split_tab_chooser (EV_TABBED_WINDOW (user_data), EV_SPLIT_DOWN);
}

static void
action_close_split_cb (GSimpleAction  *action,
		       GVariant       *parameter,
		       gpointer        user_data)
{
	EvTabbedWindow *self = EV_TABBED_WINDOW (user_data);

	ev_tabbed_window_close_split (self);
}

static void
action_move_tab_cb (GSimpleAction  *action,
		    GVariant       *parameter,
		    gpointer        user_data)
{
	EvTabbedWindow *self = EV_TABBED_WINDOW (user_data);

	ev_tabbed_window_move_tab_to_other_group (self);
}

static void
action_focus_other_pane_cb (GSimpleAction *action,
	                    GVariant      *parameter,
	                    gpointer       user_data)
{
	EvTabbedWindow *self = EV_TABBED_WINDOW (user_data);
	EvTabGroup *other = get_other_group (self, self->active_group);
	EvTabInfo *info;

	if (!self->split)
		return;
	info = get_selected_info (other);
	if (!info)
		return;

	ev_tabbed_window_set_active_group (self, other);
	ev_window_focus_view (info->controller);
}

static void
action_fullscreen_cb (GSimpleAction *action,
		      GVariant      *parameter,
		      gpointer       user_data)
{
	EvTabbedWindow *self = EV_TABBED_WINDOW (user_data);
	EvWindow *controller = ev_tabbed_window_get_active_controller (self);

	if (!self->split && controller)
		g_action_group_activate_action (G_ACTION_GROUP (controller),
		                                "fullscreen", NULL);
}

static void
action_presentation_cb (GSimpleAction *action,
		        GVariant      *parameter,
		        gpointer       user_data)
{
	EvTabbedWindow *self = EV_TABBED_WINDOW (user_data);
	EvWindow *controller = ev_tabbed_window_get_active_controller (self);

	if (!self->split && controller)
		g_action_group_activate_action (G_ACTION_GROUP (controller),
		                                "presentation", NULL);
}

static const GActionEntry shell_actions[] = {
	{ "new-tab", action_new_tab_cb },
	{ "close", action_close_tab_cb },
	{ "close-tab", action_close_tab_cb },
	{ "close-window", action_close_window_cb },
	{ "next-tab", action_next_tab_cb },
	{ "previous-tab", action_previous_tab_cb },
	{ "split-left", action_split_left_cb },
	{ "split-right", action_split_right_cb },
	{ "split-up", action_split_up_cb },
	{ "split-down", action_split_down_cb },
	{ "split-with-right", action_split_with_right_cb },
	{ "split-with-down", action_split_with_down_cb },
	{ "close-split", action_close_split_cb },
	{ "move-tab-other", action_move_tab_cb },
	{ "focus-other-pane", action_focus_other_pane_cb },
	{ "fullscreen", action_fullscreen_cb },
	{ "presentation", action_presentation_cb },
};

static void
ev_tabbed_window_dispose (GObject *object)
{
	EvTabbedWindow *self = EV_TABBED_WINDOW (object);
	EvTabGroup *groups[] = { &self->primary, &self->secondary };

	if (self->disposing) {
		G_OBJECT_CLASS (ev_tabbed_window_parent_class)->dispose (object);
		return;
	}
	self->disposing = TRUE;
	for (guint g = 0; g < G_N_ELEMENTS (groups); g++)
		detach_group_tab_bar (groups[g]);
	for (guint g = 0; g < G_N_ELEMENTS (groups); g++) {
		for (guint i = 0; i < adw_tab_view_get_n_pages (groups[g]->view); i++) {
			EvTabInfo *info = get_tab_info (adw_tab_view_get_nth_page (groups[g]->view, i));

			if (info)
				gtk_widget_insert_action_group (info->page_box, "tabs", NULL);
			if (info && info->toolbar_page)
				gtk_widget_insert_action_group (info->toolbar_page, "tabs", NULL);
			if (info)
				tab_info_prepare_controller_for_dispose (info);
		}
	}
	disconnect_action_proxy_source (self);
	if (self->normalize_idle) {
		g_source_remove (self->normalize_idle);
		self->normalize_idle = 0;
	}
	if (self->divider_idle) {
		g_source_remove (self->divider_idle);
		self->divider_idle = 0;
	}
	if (self->close_batch_idle) {
		g_source_remove (self->close_batch_idle);
		self->close_batch_idle = 0;
	}
	clear_close_batch (self);
	self->context_view = NULL;
	g_clear_object (&self->context_page);
	if (self->layout_surface && self->layout_surface_width_handler)
		g_signal_handler_disconnect (self->layout_surface,
		                             self->layout_surface_width_handler);
	self->layout_surface_width_handler = 0;
	self->layout_surface = NULL;
	self->close_batch_active = FALSE;
	g_clear_pointer (&self->proxy_actions, g_hash_table_unref);
	g_clear_object (&self->tab_actions);

	G_OBJECT_CLASS (ev_tabbed_window_parent_class)->dispose (object);
}

static void
ev_tabbed_window_finalize (GObject *object)
{
	EvTabbedWindow *self = EV_TABBED_WINDOW (object);

	g_clear_object (&self->primary.bar);
	g_clear_object (&self->secondary.bar);

	G_OBJECT_CLASS (ev_tabbed_window_parent_class)->finalize (object);
}

static void
ev_tabbed_window_constructed (GObject *object)
{
	EvTabbedWindow *self = EV_TABBED_WINDOW (object);
	EvTabGroup *groups[] = { &self->primary, &self->secondary };

	G_OBJECT_CLASS (ev_tabbed_window_parent_class)->constructed (object);

	/* GtkWindowControls observes its root GtkWindow and application. Construct it
	 * only after the AdwApplicationWindow's construct properties are installed;
	 * creating it in instance_init would expose a half-constructed window during
	 * GtkApplication::window-added. */
	for (guint g = 0; g < G_N_ELEMENTS (groups); g++) {
		groups[g]->start_controls = gtk_window_controls_new (GTK_PACK_START);
		gtk_box_prepend (GTK_BOX (groups[g]->start_action_box),
		                 groups[g]->start_controls);
		groups[g]->end_controls = gtk_window_controls_new (GTK_PACK_END);
		gtk_box_append (GTK_BOX (groups[g]->end_action_box),
		                groups[g]->end_controls);
	}
}

static void
ev_tabbed_window_class_init (EvTabbedWindowClass *klass)
{
	GObjectClass *object_class = G_OBJECT_CLASS (klass);

	object_class->constructed = ev_tabbed_window_constructed;
	object_class->dispose = ev_tabbed_window_dispose;
	object_class->finalize = ev_tabbed_window_finalize;
}

static void
ev_tabbed_window_init (EvTabbedWindow *self)
{
	self->proxy_actions = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, NULL);
	self->tab_actions = g_simple_action_group_new ();
	self->active_group = &self->primary;
	self->start_group = &self->primary;

	self->root_box = gtk_box_new (GTK_ORIENTATION_VERTICAL, 0);
	self->paned = GTK_PANED (gtk_paned_new (GTK_ORIENTATION_HORIZONTAL));
	gtk_widget_set_vexpand (GTK_WIDGET (self->paned), TRUE);
	gtk_widget_set_hexpand (GTK_WIDGET (self->paned), TRUE);
	gtk_paned_set_shrink_start_child (self->paned, FALSE);
	gtk_paned_set_shrink_end_child (self->paned, FALSE);
	gtk_paned_set_resize_start_child (self->paned, TRUE);
	gtk_paned_set_resize_end_child (self->paned, TRUE);

	init_tab_group (self, &self->primary);
	init_tab_group (self, &self->secondary);
	g_signal_connect (self, "realize", G_CALLBACK (window_realize_cb), self);
	g_signal_connect (self, "unrealize", G_CALLBACK (window_unrealize_cb), self);
	g_signal_connect (self->primary.view, "create-window",
	                  G_CALLBACK (tab_create_window_cb), self);
	g_signal_connect (self->secondary.view, "create-window",
	                  G_CALLBACK (tab_create_window_cb), self);

	gtk_paned_set_start_child (self->paned, self->primary.box);
	gtk_paned_set_end_child (self->paned, self->secondary.box);
	gtk_widget_set_visible (self->secondary.box, FALSE);
	gtk_box_append (GTK_BOX (self->root_box), GTK_WIDGET (self->paned));
	adw_application_window_set_content (ADW_APPLICATION_WINDOW (self), self->root_box);
	gtk_window_set_default_size (GTK_WINDOW (self), 960, 700);

	g_action_map_add_action_entries (G_ACTION_MAP (self), shell_actions,
	                                 G_N_ELEMENTS (shell_actions), self);
	g_action_map_add_action_entries (G_ACTION_MAP (self->tab_actions), shell_actions,
	                                 G_N_ELEMENTS (shell_actions), self);
	g_action_map_add_action_entries (G_ACTION_MAP (self->tab_actions),
	                                 tab_context_actions,
	                                 G_N_ELEMENTS (tab_context_actions), self);
	g_signal_connect (self, "close-request", G_CALLBACK (window_close_request_cb), NULL);
	g_signal_connect (self, "notify::fullscreened",
	                  G_CALLBACK (fullscreened_changed_cb), self);
	ev_tabbed_window_update_shell_actions (self);
}

EvTabbedWindow *
ev_tabbed_window_new (void)
{
	EvTabbedWindow *self = ev_tabbed_window_new_empty ();

	ev_tabbed_window_open_recent_view (self);
	return self;
}

EvWindow *
ev_tabbed_window_new_tab (EvTabbedWindow *self)
{
	EvWindow *controller;

	g_return_val_if_fail (EV_IS_TABBED_WINDOW (self), NULL);

	controller = ev_window_new ();
	if (!append_controller (self, self->active_group, controller)) {
		return NULL;
	}
	ev_window_open_recent_view (controller);

	return controller;
}

EvWindow *
ev_tabbed_window_open_recent_view (EvTabbedWindow *self)
{
	EvWindow *active;

	g_return_val_if_fail (EV_IS_TABBED_WINDOW (self), NULL);

	active = ev_tabbed_window_get_active_controller (self);
	if (active && ev_window_is_empty (active))
		return active;

	return ev_tabbed_window_new_tab (self);
}

EvWindow *
ev_tabbed_window_open_uri (EvTabbedWindow *self,
		           const char     *uri,
		           EvLinkDest     *dest,
		           EvWindowRunMode mode,
		           const char     *search_string)
{
	EvWindow *controller;

	g_return_val_if_fail (EV_IS_TABBED_WINDOW (self), NULL);
	g_return_val_if_fail (uri != NULL, NULL);
	if (!ev_file_is_local_uri (uri))
		return NULL;

	controller = ev_tabbed_window_find_uri (self, uri);
	if (controller) {
		ev_tabbed_window_focus_controller (self, controller);
		if (dest || search_string || mode != EV_WINDOW_MODE_NORMAL)
			ev_window_open_uri (controller, uri, dest, mode, search_string);
		return controller;
	}

	controller = ev_tabbed_window_get_active_controller (self);
	if (!controller || !ev_window_is_empty (controller)) {
		controller = ev_window_new ();
		if (!append_controller (self, self->active_group, controller)) {
			return NULL;
		}
	}

	ev_window_open_uri (controller, uri, dest, mode, search_string);
	return controller;
}

gboolean
ev_tabbed_window_reopen_uri (EvTabbedWindow *self,
	                     const char     *uri,
	                     gboolean        secondary_pane)
{
	EvTabGroup *group;
	EvTabInfo *info;
	EvWindow *existing;
	EvWindow *controller;

	g_return_val_if_fail (EV_IS_TABBED_WINDOW (self), FALSE);
	if (!ev_file_is_local_uri (uri))
		return FALSE;

	if (self->split)
		group = secondary_pane ? &self->secondary : &self->primary;
	else
		group = self->active_group;

	existing = ev_tabbed_window_find_uri (self, uri);
	if (existing) {
		controller = ev_window_new ();
		info = append_controller (self, group, controller);
		if (!info)
			return FALSE;
		if (!ev_window_open_copy_from (controller, existing, NULL)) {
			adw_tab_view_close_page (group->view, info->page);
			return FALSE;
		}
		return TRUE;
	}

	info = get_selected_info (group);
	if (info && ev_window_is_empty (info->controller)) {
		controller = info->controller;
		ev_tabbed_window_set_active_group (self, group);
	} else {
		controller = ev_window_new ();
		if (!append_controller (self, group, controller))
			return FALSE;
	}
	ev_window_open_uri (controller, uri, NULL, EV_WINDOW_MODE_NORMAL, NULL);

	return TRUE;
}

EvWindow *
ev_tabbed_window_open_document (EvTabbedWindow *self,
		                EvDocument     *document,
		                EvLinkDest     *dest,
		                EvWindowRunMode mode,
		                const char     *search_string)
{
	EvWindow *controller;
	const char *uri;

	g_return_val_if_fail (EV_IS_TABBED_WINDOW (self), NULL);
	g_return_val_if_fail (EV_IS_DOCUMENT (document), NULL);

	uri = ev_document_get_uri (document);
	if (uri && !ev_file_is_local_uri (uri))
		return NULL;
	controller = uri ? ev_tabbed_window_find_uri (self, uri) : NULL;
	if (controller) {
		ev_tabbed_window_focus_controller (self, controller);
		if (dest || search_string || mode != EV_WINDOW_MODE_NORMAL)
			ev_window_open_document (controller, document, dest, mode, search_string);
		return controller;
	}

	controller = ev_tabbed_window_get_active_controller (self);
	if (!controller || !ev_window_is_empty (controller)) {
		controller = ev_window_new ();
		if (!append_controller (self, self->active_group, controller))
			return NULL;
	}

	ev_window_open_document (controller, document, dest, mode, search_string);
	return controller;
}

gboolean
ev_tabbed_window_is_empty (EvTabbedWindow *self)
{
	EvTabGroup *groups[] = { &self->primary, &self->secondary };

	g_return_val_if_fail (EV_IS_TABBED_WINDOW (self), FALSE);

	for (guint g = 0; g < G_N_ELEMENTS (groups); g++) {
		for (guint i = 0; i < adw_tab_view_get_n_pages (groups[g]->view); i++) {
			EvTabInfo *info = get_tab_info (adw_tab_view_get_nth_page (groups[g]->view, i));

			if (info && !ev_window_is_empty (info->controller))
				return FALSE;
		}
	}

	return TRUE;
}

EvWindow *
ev_tabbed_window_get_active_controller (EvTabbedWindow *self)
{
	EvTabInfo *info;

	g_return_val_if_fail (EV_IS_TABBED_WINDOW (self), NULL);

	info = get_selected_info (self->active_group);
	return info ? info->controller : NULL;
}

EvWindow *
ev_tabbed_window_find_uri (EvTabbedWindow *self,
		           const char     *uri)
{
	EvTabGroup *groups[] = { &self->primary, &self->secondary };

	g_return_val_if_fail (EV_IS_TABBED_WINDOW (self), NULL);
	g_return_val_if_fail (uri != NULL, NULL);

	for (guint g = 0; g < G_N_ELEMENTS (groups); g++) {
		for (guint i = 0; i < adw_tab_view_get_n_pages (groups[g]->view); i++) {
			EvTabInfo *info = get_tab_info (adw_tab_view_get_nth_page (groups[g]->view, i));

			if (info && uris_equal (ev_window_get_uri (info->controller), uri))
				return info->controller;
		}
	}

	return NULL;
}

gboolean
ev_tabbed_window_focus_controller (EvTabbedWindow *self,
		                   EvWindow       *controller)
{
	EvTabGroup *groups[] = { &self->primary, &self->secondary };

	g_return_val_if_fail (EV_IS_TABBED_WINDOW (self), FALSE);
	g_return_val_if_fail (EV_IS_WINDOW (controller), FALSE);

	for (guint g = 0; g < G_N_ELEMENTS (groups); g++) {
		for (guint i = 0; i < adw_tab_view_get_n_pages (groups[g]->view); i++) {
			AdwTabPage *page = adw_tab_view_get_nth_page (groups[g]->view, i);
			EvTabInfo *info = get_tab_info (page);

			if (info && info->controller == controller) {
				adw_tab_view_set_selected_page (groups[g]->view, page);
				ev_tabbed_window_set_active_group (self, groups[g]);
				ev_window_focus_view (controller);
				return TRUE;
			}
		}
	}

	return FALSE;
}

void
ev_tabbed_window_foreach_tab (EvTabbedWindow *self,
		              GFunc           callback,
		              gpointer        user_data)
{
	EvTabGroup *groups[] = { &self->primary, &self->secondary };

	g_return_if_fail (EV_IS_TABBED_WINDOW (self));
	g_return_if_fail (callback != NULL);

	for (guint g = 0; g < G_N_ELEMENTS (groups); g++) {
		for (guint i = 0; i < adw_tab_view_get_n_pages (groups[g]->view); i++) {
			EvTabInfo *info = get_tab_info (adw_tab_view_get_nth_page (groups[g]->view, i));

			if (info)
				callback (info->controller, user_data);
		}
	}
}

guint
ev_tabbed_window_get_n_tabs (EvTabbedWindow *self)
{
	g_return_val_if_fail (EV_IS_TABBED_WINDOW (self), 0);

	return get_total_pages (self);
}

AdwTabView *
ev_tabbed_window_get_primary_view (EvTabbedWindow *self)
{
	g_return_val_if_fail (EV_IS_TABBED_WINDOW (self), NULL);

	return self->primary.view;
}

AdwTabView *
ev_tabbed_window_get_secondary_view (EvTabbedWindow *self)
{
	g_return_val_if_fail (EV_IS_TABBED_WINDOW (self), NULL);

	return self->secondary.view;
}

AdwTabView *
ev_tabbed_window_get_active_view (EvTabbedWindow *self)
{
	g_return_val_if_fail (EV_IS_TABBED_WINDOW (self), NULL);

	return self->active_group->view;
}

gboolean
ev_tabbed_window_is_split (EvTabbedWindow *self)
{
	g_return_val_if_fail (EV_IS_TABBED_WINDOW (self), FALSE);

	return self->split;
}

GtkOrientation
ev_tabbed_window_get_split_orientation (EvTabbedWindow *self)
{
	g_return_val_if_fail (EV_IS_TABBED_WINDOW (self), GTK_ORIENTATION_HORIZONTAL);

	return gtk_orientable_get_orientation (GTK_ORIENTABLE (self->paned));
}

static gboolean
split_window (EvTabbedWindow *self,
	      EvTabInfo      *candidate,
	      EvSplitPosition position)
{
	EvTabGroup *candidate_group;
	EvTabGroup *requested_start;
	EvTabInfo *copy_info;
	AdwTabView *source_view;
	EvWindow *copy_controller;
	GtkOrientation orientation;
	GtkOrientation previous_orientation;
	gboolean live_split;
	gboolean candidate_in_start_child;
	gboolean reset_divider;

	if (gtk_window_is_fullscreen (GTK_WINDOW (self)) ||
	    get_total_pages (self) == 0)
		return FALSE;
	if (!candidate || candidate->shell != self ||
	    !find_tab_info_view (candidate) ||
	    adw_tab_view_get_is_transferring_page (self->primary.view) ||
	    adw_tab_view_get_is_transferring_page (self->secondary.view))
		return FALSE;

	/* A single loaded document gets a second per-tab controller for the other
	 * pane. The two controllers share the EvDocument, but retain independent
	 * models, views, histories, toolbars, and action groups. */
	if (get_total_pages (self) == 1) {
		if (!ev_window_has_document (candidate->controller))
			return FALSE;

		copy_controller = ev_window_new ();
		copy_info = append_controller (self, candidate->group, copy_controller);
		if (!copy_info)
			return FALSE;
		if (!ev_window_open_copy_from (copy_info->controller,
		                               candidate->controller, NULL)) {
			adw_tab_view_close_page (copy_info->group->view, copy_info->page);
			return FALSE;
		}
	}

	orientation = position == EV_SPLIT_LEFT || position == EV_SPLIT_RIGHT ?
	              GTK_ORIENTATION_HORIZONTAL : GTK_ORIENTATION_VERTICAL;
	previous_orientation = gtk_orientable_get_orientation (
		GTK_ORIENTABLE (self->paned));
	live_split = self->split &&
	             adw_tab_view_get_n_pages (self->primary.view) > 0 &&
	             adw_tab_view_get_n_pages (self->secondary.view) > 0;
	reset_divider = !live_split || previous_orientation != orientation;

	/* A detach queues normalization for the next idle. A split action can be
	 * re-entered before that idle runs, so cancel it and rebuild a canonical
	 * unsplit primary group before creating the requested split. */
	if (self->normalize_idle) {
		g_source_remove (self->normalize_idle);
		self->normalize_idle = 0;
	}
	if (!live_split) {
		while (adw_tab_view_get_n_pages (self->secondary.view) > 0) {
			AdwTabPage *page = adw_tab_view_get_nth_page (self->secondary.view, 0);

			transfer_page_to_group (self->secondary.view, page,
			                        self->primary.view);
		}
		self->split = FALSE;
		set_start_group (self, &self->primary);
		gtk_widget_set_visible (self->secondary.box, FALSE);
	}

	source_view = find_tab_info_view (candidate);
	if (!source_view)
		return FALSE;

	/* GtkPaned start/end follow text direction. The menu names physical sides,
	 * so Left and Right invert their start-child mapping in RTL locales. */
	candidate_in_start_child =
		position == EV_SPLIT_LEFT || position == EV_SPLIT_UP;
	if (orientation == GTK_ORIENTATION_HORIZONTAL &&
	    gtk_widget_get_direction (GTK_WIDGET (self->paned)) == GTK_TEXT_DIR_RTL)
		candidate_in_start_child = !candidate_in_start_child;
	gtk_orientable_set_orientation (GTK_ORIENTABLE (self->paned), orientation);

	if (!self->split) {
		self->split = TRUE;
		gtk_widget_set_visible (self->secondary.box, TRUE);
		transfer_page_to_group (source_view, candidate->page,
		                        self->secondary.view);
		candidate_group = &self->secondary;
	} else {
		candidate_group = candidate->group;
	}

	requested_start = candidate_in_start_child ? candidate_group :
	                  get_other_group (self, candidate_group);
	set_start_group (self, requested_start);
	adw_tab_view_set_selected_page (candidate_group->view, candidate->page);
	sync_toolbar_layout (self);
	ev_tabbed_window_set_active_group (self, candidate_group);
	sync_all_title_buttons (self);
	if (reset_divider)
		queue_initial_divider (self);

	return TRUE;
}

static gboolean
split_selected_tab (EvTabbedWindow *self,
		    EvSplitPosition position)
{
	return split_window (self, get_selected_info (self->active_group), position);
}

static void
split_candidate_clicked_cb (GtkButton      *button,
		            EvTabbedWindow *self)
{
	AdwTabPage *page = g_object_get_data (G_OBJECT (button),
	                                      "ev-split-candidate-page");
	EvTabInfo *info = get_tab_info (page);
	EvSplitPosition position = GPOINTER_TO_INT (
		g_object_get_data (G_OBJECT (button), "ev-split-position")) - 1;
	GtkWidget *dialog = gtk_widget_get_ancestor (GTK_WIDGET (button),
	                                            ADW_TYPE_DIALOG);

	if (info && find_tab_info_view (info))
		split_window (self, info, position);

	if (dialog)
		adw_dialog_close (ADW_DIALOG (dialog));
}

static void
append_split_candidate (GtkListBox     *list,
		        AdwTabPage     *page,
		        EvSplitPosition position,
		        EvTabbedWindow *self)
{
	GtkWidget *row;
	GtkWidget *button;
	GtkWidget *box;
	GtkWidget *text_box;
	GtkWidget *label;
	const char *page_title = adw_tab_page_get_title (page);
	const char *tooltip = adw_tab_page_get_tooltip (page);
	const char *title = page_title && *page_title ? page_title : _("Recent Documents");
	g_autofree char *subtitle = NULL;
	g_autofree char *accessible_label = NULL;

	if (tooltip && *tooltip && g_strcmp0 (tooltip, title) != 0) {
		if (g_str_has_prefix (tooltip, "file:")) {
			g_autoptr(GFile) file = g_file_new_for_uri (tooltip);

			subtitle = g_file_get_parse_name (file);
		} else {
			subtitle = g_strdup (tooltip);
		}
	}

	if (subtitle) {
		/* Translators: the first placeholder is a tab title and the second is
		 * its local file location. */
		accessible_label = g_strdup_printf (_("%1$s — %2$s"), title, subtitle);
	} else {
		accessible_label = g_strdup (title);
	}

	row = gtk_list_box_row_new ();
	gtk_list_box_row_set_activatable (GTK_LIST_BOX_ROW (row), FALSE);
	gtk_list_box_row_set_selectable (GTK_LIST_BOX_ROW (row), FALSE);
	gtk_widget_set_focusable (row, FALSE);
	button = gtk_button_new ();
	gtk_button_set_has_frame (GTK_BUTTON (button), FALSE);
	gtk_widget_set_hexpand (button, TRUE);
	gtk_widget_set_halign (button, GTK_ALIGN_FILL);
	box = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 12);
	gtk_widget_set_margin_start (box, 12);
	gtk_widget_set_margin_end (box, 12);
	gtk_widget_set_margin_top (box, 8);
	gtk_widget_set_margin_bottom (box, 8);
	text_box = gtk_box_new (GTK_ORIENTATION_VERTICAL, 2);
	gtk_widget_set_hexpand (text_box, TRUE);
	label = gtk_label_new (title);
	gtk_label_set_ellipsize (GTK_LABEL (label), PANGO_ELLIPSIZE_END);
	gtk_label_set_xalign (GTK_LABEL (label), 0);
	gtk_widget_set_hexpand (label, TRUE);
	gtk_box_append (GTK_BOX (text_box), label);

	if (subtitle) {
		label = gtk_label_new (subtitle);
		gtk_label_set_ellipsize (GTK_LABEL (label), PANGO_ELLIPSIZE_MIDDLE);
		gtk_label_set_xalign (GTK_LABEL (label), 0);
		gtk_widget_add_css_class (label, "dim-label");
		gtk_box_append (GTK_BOX (text_box), label);
	}
	gtk_box_append (GTK_BOX (box), text_box);

	gtk_button_set_child (GTK_BUTTON (button), box);
	gtk_list_box_row_set_child (GTK_LIST_BOX_ROW (row), button);
	gtk_accessible_update_property (GTK_ACCESSIBLE (row),
	                                GTK_ACCESSIBLE_PROPERTY_LABEL,
	                                accessible_label, -1);
	gtk_accessible_update_property (GTK_ACCESSIBLE (button),
	                                GTK_ACCESSIBLE_PROPERTY_LABEL,
	                                accessible_label, -1);
	if (tooltip && *tooltip)
		gtk_widget_set_tooltip_text (button, tooltip);
	g_object_set_data_full (G_OBJECT (button), "ev-split-candidate-page",
	                        g_object_ref (page), g_object_unref);
	g_object_set_data (G_OBJECT (button), "ev-split-position",
	                   GINT_TO_POINTER (position + 1));
	g_signal_connect_object (button, "clicked",
	                         G_CALLBACK (split_candidate_clicked_cb), self, 0);
	gtk_list_box_append (list, row);
}

static void
show_split_tab_chooser (EvTabbedWindow *self,
		        EvSplitPosition position)
{
	EvTabGroup *groups[] = { &self->primary, &self->secondary };
	AdwTabPage *current;
	AdwDialog *dialog;
	GtkWidget *scrolled;
	GtkWidget *list;
	const char *title;

	if (gtk_window_is_fullscreen (GTK_WINDOW (self)) ||
	    self->split || get_total_pages (self) <= 1)
		return;

	switch (position) {
	case EV_SPLIT_RIGHT:
		title = _("Split With Tab on Right");
		break;
	case EV_SPLIT_DOWN:
		title = _("Split With Tab Below");
		break;
	default:
		return;
	}

	current = adw_tab_view_get_selected_page (self->active_group->view);
	if (!current)
		return;

	dialog = adw_alert_dialog_new (
		title, _("Choose another open tab for the second pane."));
	adw_alert_dialog_add_response (ADW_ALERT_DIALOG (dialog),
	                               "cancel", _("_Cancel"));
	adw_alert_dialog_set_close_response (ADW_ALERT_DIALOG (dialog), "cancel");
	adw_dialog_set_content_width (dialog, 440);

	list = gtk_list_box_new ();
	gtk_list_box_set_selection_mode (GTK_LIST_BOX (list), GTK_SELECTION_NONE);
	gtk_list_box_set_show_separators (GTK_LIST_BOX (list), TRUE);
	gtk_widget_add_css_class (list, "boxed-list");
	for (guint g = 0; g < G_N_ELEMENTS (groups); g++) {
		for (guint i = 0; i < adw_tab_view_get_n_pages (groups[g]->view); i++) {
			AdwTabPage *page = adw_tab_view_get_nth_page (groups[g]->view, i);

			if (page != current)
				append_split_candidate (GTK_LIST_BOX (list), page,
				                        position, self);
		}
	}

	scrolled = gtk_scrolled_window_new ();
	gtk_scrolled_window_set_policy (GTK_SCROLLED_WINDOW (scrolled),
	                                GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	gtk_scrolled_window_set_min_content_height (GTK_SCROLLED_WINDOW (scrolled), 120);
	gtk_scrolled_window_set_max_content_height (GTK_SCROLLED_WINDOW (scrolled), 360);
	gtk_scrolled_window_set_propagate_natural_height (GTK_SCROLLED_WINDOW (scrolled), TRUE);
	gtk_scrolled_window_set_child (GTK_SCROLLED_WINDOW (scrolled), list);
	adw_alert_dialog_set_extra_child (ADW_ALERT_DIALOG (dialog), scrolled);
	adw_dialog_present (dialog, GTK_WIDGET (self));
}

gboolean
ev_tabbed_window_split_left (EvTabbedWindow *self)
{
	g_return_val_if_fail (EV_IS_TABBED_WINDOW (self), FALSE);

	return split_selected_tab (self, EV_SPLIT_LEFT);
}

gboolean
ev_tabbed_window_split_right (EvTabbedWindow *self)
{
	g_return_val_if_fail (EV_IS_TABBED_WINDOW (self), FALSE);

	return split_selected_tab (self, EV_SPLIT_RIGHT);
}

gboolean
ev_tabbed_window_split_up (EvTabbedWindow *self)
{
	g_return_val_if_fail (EV_IS_TABBED_WINDOW (self), FALSE);

	return split_selected_tab (self, EV_SPLIT_UP);
}

gboolean
ev_tabbed_window_split_down (EvTabbedWindow *self)
{
	g_return_val_if_fail (EV_IS_TABBED_WINDOW (self), FALSE);

	return split_selected_tab (self, EV_SPLIT_DOWN);
}

EvWindow *
ev_tabbed_window_open_copy_in_new_tab (EvTabbedWindow *self,
			               EvWindow       *source,
			               EvLinkDest     *dest)
{
	EvTabInfo *info;

	g_return_val_if_fail (EV_IS_TABBED_WINDOW (self), NULL);
	g_return_val_if_fail (EV_IS_WINDOW (source), NULL);

	info = append_controller (self, self->active_group, ev_window_new ());
	if (!info)
		return NULL;
	if (!ev_window_open_copy_from (info->controller, source, dest)) {
		adw_tab_view_close_page (info->group->view, info->page);
		return NULL;
	}
	ev_tabbed_window_focus_controller (self, info->controller);

	return info->controller;
}

gboolean
ev_tabbed_window_open_copy_in_split (EvTabbedWindow *self,
			             EvWindow       *source,
			             EvLinkDest     *dest)
{
	EvTabInfo *source_info;
	EvTabGroup *source_group;
	EvTabInfo *copy_info;

	g_return_val_if_fail (EV_IS_TABBED_WINDOW (self), FALSE);
	g_return_val_if_fail (EV_IS_WINDOW (source), FALSE);

	if (gtk_window_is_fullscreen (GTK_WINDOW (self)))
		return FALSE;

	source_info = find_info_by_controller (self, source);
	source_group = source_info ? source_info->group : self->active_group;

	/* Already split: the second pane exists, so open the destination there as a
	 * new tab in the pane adjacent to the source (the other group) rather than
	 * nesting another split. */
	if (self->split) {
		EvTabGroup *target = get_other_group (self, source_group);

		copy_info = append_controller (self, target, ev_window_new ());
		if (!copy_info)
			return FALSE;
		if (!ev_window_open_copy_from (copy_info->controller, source, dest)) {
			adw_tab_view_close_page (copy_info->group->view, copy_info->page);
			return FALSE;
		}
		ev_tabbed_window_set_active_group (self, target);
		ev_window_focus_view (copy_info->controller);

		return TRUE;
	}

	/* Not split yet: create the destination copy in the source's group, then
	 * hand it to split_window as the candidate so it moves into a fresh
	 * right-hand pane while the source stays on the left. No chooser is needed
	 * because the new pane's content (the link destination) is already known. */
	copy_info = append_controller (self, source_group, ev_window_new ());
	if (!copy_info)
		return FALSE;
	if (!ev_window_open_copy_from (copy_info->controller, source, dest)) {
		adw_tab_view_close_page (copy_info->group->view, copy_info->page);
		return FALSE;
	}

	return split_window (self, copy_info, EV_SPLIT_RIGHT);
}

void
ev_tabbed_window_close_split (EvTabbedWindow *self)
{
	EvTabInfo *selected;
	AdwTabPage *selected_page = NULL;

	g_return_if_fail (EV_IS_TABBED_WINDOW (self));
	if (!self->split)
		return;

	selected = get_selected_info (&self->secondary);
	if (self->active_group == &self->secondary && selected)
		selected_page = selected->page;

	while (adw_tab_view_get_n_pages (self->secondary.view) > 0) {
		AdwTabPage *page = adw_tab_view_get_nth_page (self->secondary.view, 0);

		transfer_page_to_group (self->secondary.view, page,
		                        self->primary.view);
	}

	set_start_group (self, &self->primary);
	self->split = FALSE;
	sync_toolbar_layout (self);
	gtk_widget_set_visible (self->secondary.box, FALSE);
	if (selected_page)
		adw_tab_view_set_selected_page (self->primary.view, selected_page);
	sync_all_title_buttons (self);
	ev_tabbed_window_set_active_group (self, &self->primary);
}

gboolean
ev_tabbed_window_move_tab_to_other_group (EvTabbedWindow *self)
{
	EvTabInfo *active;
	EvTabGroup *other;

	g_return_val_if_fail (EV_IS_TABBED_WINDOW (self), FALSE);
	if (!self->split)
		return FALSE;

	active = get_selected_info (self->active_group);
	if (!active)
		return FALSE;

	other = get_other_group (self, self->active_group);
	transfer_page_to_group (active->group->view, active->page, other->view);
	adw_tab_view_set_selected_page (other->view, active->page);
	sync_all_title_buttons (self);
	ev_tabbed_window_set_active_group (self, other);

	return TRUE;
}

void
ev_tabbed_window_close_active_tab (EvTabbedWindow *self)
{
	AdwTabPage *page;

	g_return_if_fail (EV_IS_TABBED_WINDOW (self));

	page = adw_tab_view_get_selected_page (self->active_group->view);
	if (page)
		adw_tab_view_close_page (self->active_group->view, page);
}

gboolean
ev_tabbed_window_select_next_tab (EvTabbedWindow *self)
{
	EvTabGroup *other;

	g_return_val_if_fail (EV_IS_TABBED_WINDOW (self), FALSE);
	if (gtk_window_is_fullscreen (GTK_WINDOW (self)))
		return FALSE;

	if (adw_tab_view_select_next_page (self->active_group->view))
		return TRUE;
	if (!self->split && adw_tab_view_get_n_pages (self->active_group->view) > 1) {
		adw_tab_view_set_selected_page (self->active_group->view,
		                                adw_tab_view_get_nth_page (self->active_group->view, 0));
		return TRUE;
	}

	other = get_other_group (self, self->active_group);
	if (!self->split || adw_tab_view_get_n_pages (other->view) == 0)
		return FALSE;

	adw_tab_view_set_selected_page (other->view,
	                                adw_tab_view_get_nth_page (other->view, 0));
	ev_tabbed_window_set_active_group (self, other);
	return TRUE;
}

gboolean
ev_tabbed_window_select_previous_tab (EvTabbedWindow *self)
{
	EvTabGroup *other;
	guint n_pages;

	g_return_val_if_fail (EV_IS_TABBED_WINDOW (self), FALSE);
	if (gtk_window_is_fullscreen (GTK_WINDOW (self)))
		return FALSE;

	if (adw_tab_view_select_previous_page (self->active_group->view))
		return TRUE;
	n_pages = adw_tab_view_get_n_pages (self->active_group->view);
	if (!self->split && n_pages > 1) {
		adw_tab_view_set_selected_page (self->active_group->view,
		                                adw_tab_view_get_nth_page (self->active_group->view, n_pages - 1));
		return TRUE;
	}

	other = get_other_group (self, self->active_group);
	n_pages = adw_tab_view_get_n_pages (other->view);
	if (!self->split || n_pages == 0)
		return FALSE;

	adw_tab_view_set_selected_page (other->view,
	                                adw_tab_view_get_nth_page (other->view, n_pages - 1));
	ev_tabbed_window_set_active_group (self, other);
	return TRUE;
}

void
ev_tabbed_window_set_chrome_visible (EvTabbedWindow *self,
	                             gboolean        visible)
{
	EvTabGroup *groups[] = { &self->primary, &self->secondary };

	g_return_if_fail (EV_IS_TABBED_WINDOW (self));

	for (guint i = 0; i < G_N_ELEMENTS (groups); i++) {
		gtk_widget_set_visible (GTK_WIDGET (groups[i]->bar), visible);
		gtk_widget_set_hexpand (GTK_WIDGET (groups[i]->bar), visible);
		gtk_widget_set_hexpand (GTK_WIDGET (groups[i]->toolbar_stack), TRUE);
		for (int page_index = 0;
		     page_index < adw_tab_view_get_n_pages (groups[i]->view);
		     page_index++) {
			EvTabInfo *info = get_tab_info (
				adw_tab_view_get_nth_page (groups[i]->view, page_index));
			AdwHeaderBar *header;

			if (!info || !info->controller)
				continue;
			header = ev_window_get_toolbar (info->controller);
			if (header)
				gtk_widget_set_visible (GTK_WIDGET (header), visible);
		}
	}
}
