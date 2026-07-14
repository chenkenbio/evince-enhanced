/* this file is part of evince, a gnome document viewer
 *
 *  Copyright (C) 2004 Martin Kretzschmar
 *  Copyright © 2010, 2012 Christian Persch
 *
 *  Author:
 *    Martin Kretzschmar <martink@gnome.org>
 *
 * Evince is free software; you can redistribute it and/or modify it
 * under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * Evince is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301, USA.
 */


#include <config.h>
#include <stdlib.h>
#include <string.h>

#include <glib.h>
#include <glib/gi18n.h>
#include <glib/gstdio.h>
#include <gtk/gtk.h>
#include <adwaita.h>
#include <unistd.h>

#include "ev-application.h"
#include "ev-closed-tabs.h"
#include "ev-file-helpers.h"
#include "ev-tabbed-window.h"

#ifdef ENABLE_DBUS
#include "ev-gdbus-generated.h"
#endif /* ENABLE_DBUS */

/* A remote command-line process tags every open request from one
 * --new-window invocation with the same token. The primary process maps that
 * token to one weakly held tab host, so requests from concurrent processes can
 * interleave without sharing routing state. */
typedef struct {
	GWeakRef target;
	guint    remaining_opens;
} EvOpenBatch;

struct _EvApplication {
	AdwApplication base_instance;

	gchar *uri;
	GHashTable *open_batches;
	gchar      *outgoing_batch_token;
	guint       outgoing_batch_remaining;

	gchar *dot_dir;
	GSettings *shortcut_settings;
	GtkWindow *preferences_window;
	gboolean updating_shortcuts;
	EvClosedTabs *closed_tabs;

#ifdef ENABLE_DBUS
        EvEvinceApplication *skeleton;
	GHashTable *registered_uris;
#endif
};

struct _EvApplicationClass {
	AdwApplicationClass base_class;
};

G_DEFINE_TYPE (EvApplication, ev_application, ADW_TYPE_APPLICATION)

#define EV_SETTINGS_SCHEMA "io.github.chenkenbio.EvinceEnhanced"
#define UNDERLINE_SHORTCUTS_KEY "underline-annotation-shortcuts"
#define STRIKE_OUT_SHORTCUTS_KEY "strike-out-annotation-shortcuts"
#define HIGHLIGHT_COLOR_KEY "highlight-annotation-color"
#define UNDERLINE_COLOR_KEY "underline-annotation-color"
#define STRIKE_OUT_COLOR_KEY "strike-out-annotation-color"
#define FREE_TEXT_COLOR_KEY "free-text-annotation-color"
#define FREE_TEXT_FONT_FAMILY_KEY "free-text-annotation-font-family"
#define FREE_TEXT_FONT_SIZE_KEY "free-text-annotation-font-size"

typedef struct {
	const char *settings_key;
	const char *action_name;
} AnnotationShortcut;

static const AnnotationShortcut annotation_shortcuts[] = {
	{ UNDERLINE_SHORTCUTS_KEY, "win.underline-annotation" },
	{ STRIKE_OUT_SHORTCUTS_KEY, "win.strike-out-annotation" },
};

static void _ev_application_open_uri_at_dest (EvApplication  *application,
					      const gchar    *uri,
					      GdkDisplay     *display,
					      EvLinkDest     *dest,
					      EvWindowRunMode mode,
					      const gchar    *search_string,
					      guint           timestamp);
static void ev_application_dispatch_open (EvApplication  *application,
					  const gchar    *uri,
					  GdkDisplay     *display,
					  EvLinkDest     *dest,
					  EvWindowRunMode mode,
					  const gchar    *search_string,
					  guint           timestamp,
					  const gchar    *batch_token);
static void ev_application_launch_external_uri (const char *uri,
						GdkDisplay *display,
						guint       timestamp);
static void ev_application_preferences_action (GSimpleAction *action,
					       GVariant      *parameter,
					       gpointer       user_data);
static gboolean parse_annotation_shortcut (const char       *text,
					    char            **canonical,
					    const char      **error_message);

static EvTabbedWindow *
ev_application_create_tabbed_window (EvApplication *application,
				     GdkDisplay    *display)
{
	EvTabbedWindow *window;

	g_return_val_if_fail (EV_IS_APPLICATION (application), NULL);
	window = ev_tabbed_window_new ();

	if (display)
		gtk_window_set_display (GTK_WINDOW (window), display);

	gtk_window_present (GTK_WINDOW (window));
	return window;
}

static void
ev_open_batch_free (EvOpenBatch *batch)
{
	g_weak_ref_clear (&batch->target);
	g_free (batch);
}

static void
ev_application_add_open_batch (EvApplication  *application,
			       const char     *token,
			       EvTabbedWindow *target,
			       guint           n_opens)
{
	EvOpenBatch *batch;

	g_return_if_fail (token != NULL && token[0] != '\0');
	g_return_if_fail (EV_IS_TABBED_WINDOW (target));
	g_return_if_fail (n_opens > 0);

	batch = g_new0 (EvOpenBatch, 1);
	g_weak_ref_init (&batch->target, target);
	batch->remaining_opens = n_opens;
	g_hash_table_insert (application->open_batches, g_strdup (token), batch);
}

static EvTabbedWindow *
ev_application_take_open_batch_target (EvApplication *application,
				       const char    *token)
{
	EvOpenBatch *batch;
	EvTabbedWindow *target;

	if (!token || token[0] == '\0')
		return NULL;

	batch = g_hash_table_lookup (application->open_batches, token);
	if (!batch)
		return NULL;

	target = g_weak_ref_get (&batch->target);
	if (batch->remaining_opens > 0)
		batch->remaining_opens--;
	if (batch->remaining_opens == 0)
		g_hash_table_remove (application->open_batches, token);

	return target;
}

static void
ev_application_begin_outgoing_batch (EvApplication *application,
				     guint          n_opens)
{
	g_clear_pointer (&application->outgoing_batch_token, g_free);
	application->outgoing_batch_token = g_uuid_string_random ();
	application->outgoing_batch_remaining = n_opens;
}

static void
ev_application_consume_outgoing_batch (EvApplication *application)
{
	if (application->outgoing_batch_remaining == 0)
		return;

	application->outgoing_batch_remaining--;
	if (application->outgoing_batch_remaining == 0)
		g_clear_pointer (&application->outgoing_batch_token, g_free);
}

static void
ev_application_new_window_action (GSimpleAction *action,
				  GVariant      *parameter,
				  gpointer       user_data)
{
	ev_application_new_window (EV_APPLICATION (user_data),
	                           gdk_display_get_default (), GDK_CURRENT_TIME);
}

static void
ev_application_new_window_for_files_action (GSimpleAction *action,
					    GVariant      *parameter,
					    gpointer       user_data)
{
	EvApplication *application = EV_APPLICATION (user_data);
	EvTabbedWindow *window;
	const char *token;
	guint n_opens;

	g_variant_get (parameter, "(&su)", &token, &n_opens);
	if (token[0] == '\0' || n_opens == 0 ||
	    g_hash_table_contains (application->open_batches, token))
		return;

	window = ev_application_create_tabbed_window (application,
	                                             gdk_display_get_default ());
	ev_application_add_open_batch (application, token, window, n_opens);
}

static void
ev_application_update_reopen_action (EvApplication *application)
{
	GAction *action = g_action_map_lookup_action (G_ACTION_MAP (application),
	                                             "reopen-closed-tab");

	if (action)
		g_simple_action_set_enabled (
			G_SIMPLE_ACTION (action),
			!ev_closed_tabs_is_empty (application->closed_tabs));
}

static EvTabbedWindow *
ev_application_get_reopen_target (EvApplication *application)
{
	GtkWindow *active;
	GList *windows;

	active = gtk_application_get_active_window (GTK_APPLICATION (application));
	if (EV_IS_TABBED_WINDOW (active))
		return EV_TABBED_WINDOW (active);

	windows = gtk_application_get_windows (GTK_APPLICATION (application));
	for (GList *l = windows; l; l = l->next) {
		if (EV_IS_TABBED_WINDOW (l->data))
			return EV_TABBED_WINDOW (l->data);
	}

	return ev_application_create_tabbed_window (application,
	                                            gdk_display_get_default ());
}

static void
ev_application_reopen_closed_tab_action (GSimpleAction *action,
	                                 GVariant      *parameter,
	                                 gpointer       user_data)
{
	EvApplication *application = EV_APPLICATION (user_data);
	EvTabbedWindow *target;
	g_autoptr(EvClosedTab) tab = NULL;
	gboolean secondary_pane;

	tab = ev_closed_tabs_pop (application->closed_tabs);
	if (!tab)
		return;

	target = ev_application_get_reopen_target (application);
	secondary_pane = ev_closed_tab_get_pane (tab) ==
	                 EV_CLOSED_TAB_SECONDARY_PANE;
	if (!target ||
	    !ev_tabbed_window_reopen_uri (target, ev_closed_tab_get_uri (tab),
	                                  secondary_pane)) {
		ev_closed_tabs_push (application->closed_tabs,
		                     ev_closed_tab_get_uri (tab),
		                     ev_closed_tab_get_pane (tab));
	} else {
		gtk_window_present (GTK_WINDOW (target));
	}

	ev_application_update_reopen_action (application);
}

/**
 * ev_application_new:
 *
 * Creates a new #EvApplication instance.
 *
 * Returns: (transfer full): a newly created #EvApplication
 */
EvApplication *
ev_application_new (void)
{
  const GApplicationFlags flags = G_APPLICATION_DEFAULT_FLAGS;

  return g_object_new (EV_TYPE_APPLICATION,
                       "application-id", APPLICATION_ID,
                       "flags", flags,
                       NULL);
}

static GVariant *
ev_application_build_open_request (const gchar     *uri,
				   GdkDisplay      *display,
				   EvLinkDest     *dest,
				   EvWindowRunMode mode,
				   const gchar     *search_string,
				   guint            timestamp,
				   const gchar     *batch_token)
{
	GVariantBuilder builder;

	g_variant_builder_init (&builder, G_VARIANT_TYPE_VARDICT);
	g_variant_builder_add (&builder, "{sv}", "uri", g_variant_new_string (uri));
	g_variant_builder_add (&builder, "{sv}", "mode", g_variant_new_uint32 (mode));
	g_variant_builder_add (&builder, "{sv}", "timestamp", g_variant_new_uint32 (timestamp));

	if (display)
		g_variant_builder_add (&builder, "{sv}", "display",
		                       g_variant_new_string (gdk_display_get_name (display)));
	if (search_string)
		g_variant_builder_add (&builder, "{sv}", "find-string",
		                       g_variant_new_string (search_string));
	if (batch_token)
		g_variant_builder_add (&builder, "{sv}", "batch-token",
		                       g_variant_new_string (batch_token));

	if (dest) {
		switch (ev_link_dest_get_dest_type (dest)) {
		case EV_LINK_DEST_TYPE_PAGE_LABEL:
			g_variant_builder_add (&builder, "{sv}", "page-label",
			                       g_variant_new_string (ev_link_dest_get_page_label (dest)));
			break;
		case EV_LINK_DEST_TYPE_PAGE:
		case EV_LINK_DEST_TYPE_XYZ:
		case EV_LINK_DEST_TYPE_FIT:
		case EV_LINK_DEST_TYPE_FITH:
		case EV_LINK_DEST_TYPE_FITV:
		case EV_LINK_DEST_TYPE_FITR:
			g_variant_builder_add (&builder, "{sv}", "page-index",
			                       g_variant_new_uint32 (ev_link_dest_get_page (dest)));
			break;
		case EV_LINK_DEST_TYPE_NAMED:
			g_variant_builder_add (&builder, "{sv}", "named-dest",
			                       g_variant_new_string (ev_link_dest_get_named_dest (dest)));
			break;
		default:
			break;
		}
	}

	return g_variant_builder_end (&builder);
}

static void
ev_application_open_request_action (GSimpleAction *action,
				    GVariant      *parameter,
				    gpointer       user_data)
{
	EvApplication *application = EV_APPLICATION (user_data);
	const gchar *uri = NULL;
	const gchar *search_string = NULL;
	const gchar *batch_token = NULL;
	const gchar *value = NULL;
	GdkDisplay *display = NULL;
	EvLinkDest *dest = NULL;
	guint mode = EV_WINDOW_MODE_NORMAL;
	guint timestamp = GDK_CURRENT_TIME;
	guint page;

	if (!g_variant_lookup (parameter, "uri", "&s", &uri) || !uri)
		return;

	display = gdk_display_get_default ();

	g_variant_lookup (parameter, "mode", "u", &mode);
	g_variant_lookup (parameter, "timestamp", "u", &timestamp);
	g_variant_lookup (parameter, "find-string", "&s", &search_string);
	g_variant_lookup (parameter, "batch-token", "&s", &batch_token);

	if (g_variant_lookup (parameter, "page-label", "&s", &value))
		dest = ev_link_dest_new_page_label (value);
	else if (g_variant_lookup (parameter, "named-dest", "&s", &value))
		dest = ev_link_dest_new_named (value);
	else if (g_variant_lookup (parameter, "page-index", "u", &page))
		dest = ev_link_dest_new_page (page);

	ev_application_dispatch_open (application, uri, display, dest,
	                              mode, search_string, timestamp, batch_token);
	g_clear_object (&dest);
}

static const GActionEntry application_actions[] = {
	{ "open-request", ev_application_open_request_action, "a{sv}" },
	{ "new-window", ev_application_new_window_action },
	{ "new-window-for-files", ev_application_new_window_for_files_action, "(su)" },
	{ "reopen-closed-tab", ev_application_reopen_closed_tab_action },
	{ "preferences", ev_application_preferences_action }
};

static void
ev_application_apply_annotation_shortcuts (EvApplication *application)
{
	g_auto(GStrv) configured_underline = NULL;
	g_auto(GStrv) configured_strike_out = NULL;
	g_autoptr(GPtrArray) underline = g_ptr_array_new_with_free_func (g_free);
	g_autoptr(GPtrArray) strike_out = g_ptr_array_new_with_free_func (g_free);
	g_autoptr(GHashTable) claimed = g_hash_table_new_full (g_str_hash, g_str_equal,
	                                                     g_free, NULL);
	GStrv configured[] = { configured_underline, configured_strike_out };
	GPtrArray *valid[] = { underline, strike_out };
	const char * const no_accels[] = { NULL };

	if (application->updating_shortcuts)
		return;
	application->updating_shortcuts = TRUE;

	configured_underline = g_settings_get_strv (application->shortcut_settings,
	                                            annotation_shortcuts[0].settings_key);
	configured_strike_out = g_settings_get_strv (application->shortcut_settings,
	                                             annotation_shortcuts[1].settings_key);
	configured[0] = configured_underline;
	configured[1] = configured_strike_out;

	/* Remove stale mappings first. Core accelerators are then visible through
	 * gtk_application_get_actions_for_accel(), while cross-annotation
	 * conflicts are resolved deterministically with @claimed below. */
	for (guint group = 0; group < G_N_ELEMENTS (annotation_shortcuts); group++)
		gtk_application_set_accels_for_action (GTK_APPLICATION (application),
		                                       annotation_shortcuts[group].action_name,
		                                       no_accels);

	for (guint group = 0; group < G_N_ELEMENTS (configured); group++) {
		for (guint i = 0; configured[group][i]; i++) {
			g_autofree char *canonical = NULL;
			g_auto(GStrv) actions = NULL;
			gboolean core_conflict = FALSE;

			if (!parse_annotation_shortcut (configured[group][i], &canonical,
			                                NULL) || !canonical)
				continue;

			actions = gtk_application_get_actions_for_accel (
				GTK_APPLICATION (application), canonical);
			for (guint action_index = 0; actions[action_index]; action_index++) {
				if (g_str_equal (actions[action_index],
				                 annotation_shortcuts[0].action_name) ||
				    g_str_equal (actions[action_index],
				                 annotation_shortcuts[1].action_name))
					continue;
				core_conflict = TRUE;
				break;
			}
			if (core_conflict || g_hash_table_contains (claimed, canonical))
				continue;

			g_hash_table_add (claimed, g_strdup (canonical));
			g_ptr_array_add (valid[group], g_steal_pointer (&canonical));
		}
		g_ptr_array_add (valid[group], NULL);
		gtk_application_set_accels_for_action (GTK_APPLICATION (application),
		                                       annotation_shortcuts[group].action_name,
		                                       (const char * const *) valid[group]->pdata);
	}

	/* Keep Preferences and external gsettings users in sync with the actual
	 * runtime mapping. If a policy backend is read-only, the sanitized runtime
	 * accelerators above still remain safe and unambiguous. */
	for (guint group = 0; group < G_N_ELEMENTS (configured); group++) {
		if (!g_strv_equal ((const char * const *) configured[group],
		                   (const char * const *) valid[group]->pdata))
			g_settings_set_strv (application->shortcut_settings,
			                     annotation_shortcuts[group].settings_key,
			                     (const char * const *) valid[group]->pdata);
	}

	application->updating_shortcuts = FALSE;
}

static void
annotation_shortcuts_changed_cb (GSettings     *settings,
				 const char    *key,
				 EvApplication *application)
{
	ev_application_apply_annotation_shortcuts (application);
}

static gboolean
parse_annotation_shortcut (const char       *text,
	                   char            **canonical,
	                   const char      **error_message)
{
	guint accelerator_key;
	GdkModifierType accelerator_mods;
	gunichar printable;

	if (canonical)
		*canonical = NULL;
	if (error_message)
		*error_message = NULL;
	if (!text || text[0] == '\0')
		return TRUE;

	if (!gtk_accelerator_parse (text, &accelerator_key, &accelerator_mods) ||
	    !gtk_accelerator_valid (accelerator_key, accelerator_mods)) {
		if (error_message)
			*error_message = _("Enter a valid shortcut, such as <Ctrl>U");
		return FALSE;
	}

	printable = gdk_keyval_to_unicode (accelerator_key);
	if (printable && g_unichar_isprint (printable) &&
	    !(accelerator_mods & (GDK_CONTROL_MASK | GDK_ALT_MASK |
	                          GDK_SUPER_MASK | GDK_META_MASK))) {
		if (error_message)
			*error_message = _("Include Ctrl, Alt, or Super with printable keys");
		return FALSE;
	}

	if (canonical)
		*canonical = gtk_accelerator_name (accelerator_key, accelerator_mods);
	return TRUE;
}

static void
shortcut_entry_set_error (GtkWidget  *row,
	                  const char *message)
{
	GtkWidget *warning = g_object_get_data (G_OBJECT (row), "warning-icon");

	if (message) {
		gtk_widget_add_css_class (row, "error");
		gtk_widget_set_tooltip_text (row, message);
	} else {
		gtk_widget_remove_css_class (row, "error");
		gtk_widget_set_tooltip_text (row, NULL);
	}
	if (warning) {
		gtk_widget_set_tooltip_text (warning, message);
		gtk_widget_set_visible (warning, message != NULL);
	}
}

static void
shortcut_entry_changed_cb (GtkEditable *editable,
	                   EvApplication *application)
{
	const char *error_message = NULL;
	const char *action_name = g_object_get_data (G_OBJECT (editable), "action-name");
	g_autofree char *canonical = NULL;
	g_auto(GStrv) actions = NULL;

	parse_annotation_shortcut (gtk_editable_get_text (editable), &canonical,
	                           &error_message);
	if (!error_message && canonical) {
		actions = gtk_application_get_actions_for_accel (
			GTK_APPLICATION (application), canonical);
		for (guint i = 0; actions[i]; i++) {
			if (!g_str_equal (actions[i], action_name)) {
				error_message = _("This shortcut is already in use");
				break;
			}
		}
	}
	shortcut_entry_set_error (GTK_WIDGET (editable), error_message);
}

static void
shortcut_entry_apply_cb (AdwEntryRow  *row,
	                 EvApplication *application)
{
	const char *settings_key = g_object_get_data (G_OBJECT (row), "settings-key");
	const char *action_name = g_object_get_data (G_OBJECT (row), "action-name");
	const char *text = gtk_editable_get_text (GTK_EDITABLE (row));
	const char *error_message = NULL;
	g_autofree char *canonical = NULL;
	g_auto(GStrv) actions = NULL;
	g_auto(GStrv) old_values = NULL;
	g_autoptr(GPtrArray) values = g_ptr_array_new_with_free_func (g_free);

	if (!parse_annotation_shortcut (text, &canonical, &error_message)) {
		shortcut_entry_set_error (GTK_WIDGET (row), error_message);
		return;
	}
	if (canonical) {
		actions = gtk_application_get_actions_for_accel (
			GTK_APPLICATION (application), canonical);
		for (guint i = 0; actions[i]; i++) {
			if (!g_str_equal (actions[i], action_name)) {
				shortcut_entry_set_error (GTK_WIDGET (row),
				                          _("This shortcut is already in use"));
				return;
			}
		}
	}

	old_values = g_settings_get_strv (application->shortcut_settings, settings_key);
	if (canonical) {
		g_ptr_array_add (values, g_strdup (canonical));
		/* Preserve aliases configured outside the GUI while replacing only the
		 * primary shortcut shown by this compact preference row. */
		for (guint i = 1; old_values[i]; i++)
			g_ptr_array_add (values, g_strdup (old_values[i]));
	}
	g_ptr_array_add (values, NULL);

	if (!g_settings_set_strv (application->shortcut_settings, settings_key,
	                          (const char * const *) values->pdata)) {
		shortcut_entry_set_error (GTK_WIDGET (row),
		                          _("This setting cannot be changed"));
		return;
	}

	shortcut_entry_set_error (GTK_WIDGET (row), NULL);
	if (canonical && g_strcmp0 (text, canonical) != 0)
		gtk_editable_set_text (GTK_EDITABLE (row), canonical);
}

static GtkWidget *
create_shortcut_entry (EvApplication *application,
		       const char    *title,
		       const char    *settings_key,
		       const char    *action_name)
{
	GtkWidget *row = adw_entry_row_new ();
	GtkWidget *warning = gtk_image_new_from_icon_name ("dialog-warning-symbolic");
	g_auto(GStrv) shortcuts = g_settings_get_strv (application->shortcut_settings,
	                                               settings_key);

	adw_preferences_row_set_title (ADW_PREFERENCES_ROW (row), title);
	adw_entry_row_set_show_apply_button (ADW_ENTRY_ROW (row), TRUE);
	gtk_widget_set_visible (warning, FALSE);
	gtk_accessible_update_property (GTK_ACCESSIBLE (warning),
	                                GTK_ACCESSIBLE_PROPERTY_LABEL,
	                                _("Invalid shortcut"), -1);
	adw_entry_row_add_suffix (ADW_ENTRY_ROW (row), warning);
	g_object_set_data (G_OBJECT (row), "warning-icon", warning);
	g_object_set_data (G_OBJECT (row), "settings-key", (gpointer) settings_key);
	g_object_set_data (G_OBJECT (row), "action-name", (gpointer) action_name);
	gtk_editable_set_text (GTK_EDITABLE (row), shortcuts[0] ? shortcuts[0] : "");
	gtk_widget_set_sensitive (row,
	                          g_settings_is_writable (application->shortcut_settings,
	                                                  settings_key));
	g_signal_connect_object (row, "changed", G_CALLBACK (shortcut_entry_changed_cb),
	                         application, 0);
	g_signal_connect_object (row, "apply", G_CALLBACK (shortcut_entry_apply_cb),
	                         application, 0);
	shortcut_entry_changed_cb (GTK_EDITABLE (row), application);

	return row;
}

static gboolean
annotation_color_get_mapping (GValue   *value,
	                      GVariant *variant,
	                      gpointer  user_data)
{
	GdkRGBA color;

	if (!gdk_rgba_parse (&color, g_variant_get_string (variant, NULL)) &&
	    !gdk_rgba_parse (&color, user_data))
		return FALSE;

	g_value_set_boxed (value, &color);
	return TRUE;
}

static GVariant *
annotation_color_set_mapping (const GValue       *value,
	                      const GVariantType *expected_type,
	                      gpointer            user_data)
{
	const GdkRGBA *color = g_value_get_boxed (value);
	g_autofree char *serialized = NULL;

	(void) expected_type;
	(void) user_data;

	if (!color)
		return NULL;

	serialized = gdk_rgba_to_string (color);
	return g_variant_new_string (serialized);
}

static GtkWidget *
create_annotation_color_row (EvApplication *application,
	                     const char    *title,
	                     const char    *settings_key,
	                     const char    *fallback)
{
	GtkWidget *row = adw_action_row_new ();
	GtkWidget *button;

#if GTK_CHECK_VERSION(4, 10, 0)
	GtkColorDialog *dialog = gtk_color_dialog_new ();

	gtk_color_dialog_set_title (dialog, title);
	gtk_color_dialog_set_with_alpha (dialog, FALSE);
	button = gtk_color_dialog_button_new (dialog);
#else
	button = gtk_color_button_new ();
	gtk_color_button_set_title (GTK_COLOR_BUTTON (button), title);
	gtk_color_chooser_set_use_alpha (GTK_COLOR_CHOOSER (button), FALSE);
#endif

	adw_preferences_row_set_title (ADW_PREFERENCES_ROW (row), title);
	gtk_widget_add_css_class (button, "circular");
	gtk_widget_set_valign (button, GTK_ALIGN_CENTER);
	adw_action_row_add_suffix (ADW_ACTION_ROW (row), button);
	adw_action_row_set_activatable_widget (ADW_ACTION_ROW (row), button);
	g_settings_bind_with_mapping (application->shortcut_settings,
	                              settings_key,
	                              button,
	                              "rgba",
	                              G_SETTINGS_BIND_DEFAULT,
	                              annotation_color_get_mapping,
	                              annotation_color_set_mapping,
	                              (gpointer) fallback,
	                              NULL);
	g_settings_bind_writable (application->shortcut_settings,
	                          settings_key,
	                          button,
	                          "sensitive",
	                          FALSE);

	return row;
}

static gboolean
font_family_get_mapping (GValue   *value,
			 GVariant *variant,
			 gpointer  user_data)
{
	const gchar *family = g_variant_get_string (variant, NULL);
	PangoFontDescription *desc = pango_font_description_new ();

	(void) user_data;
	pango_font_description_set_family (desc,
	                                   family && family[0] ? family : "Sans");
	g_value_take_boxed (value, desc);
	return TRUE;
}

static GVariant *
font_family_set_mapping (const GValue       *value,
			 const GVariantType *expected_type,
			 gpointer            user_data)
{
	const PangoFontDescription *desc = g_value_get_boxed (value);
	const gchar *family = desc ? pango_font_description_get_family (desc) : NULL;

	(void) expected_type;
	(void) user_data;
	return g_variant_new_string (family && family[0] ? family : "Sans");
}

static GtkWidget *
create_free_text_font_family_row (EvApplication *application)
{
	GtkWidget *row = adw_action_row_new ();
	GtkWidget *button;

#if GTK_CHECK_VERSION(4, 10, 0)
	GtkFontDialog *dialog = gtk_font_dialog_new ();

	gtk_font_dialog_set_title (dialog, _("Choose a Font Family"));
	button = gtk_font_dialog_button_new (dialog);
	gtk_font_dialog_button_set_level (GTK_FONT_DIALOG_BUTTON (button),
	                                  GTK_FONT_LEVEL_FAMILY);
	g_settings_bind_with_mapping (application->shortcut_settings,
	                              FREE_TEXT_FONT_FAMILY_KEY,
	                              button,
	                              "font-desc",
	                              G_SETTINGS_BIND_DEFAULT,
	                              font_family_get_mapping,
	                              font_family_set_mapping,
	                              NULL,
	                              NULL);
#else
	button = gtk_font_button_new ();
	gtk_font_button_set_title (GTK_FONT_BUTTON (button), _("Choose a Font Family"));
	gtk_font_chooser_set_level (GTK_FONT_CHOOSER (button),
	                            GTK_FONT_CHOOSER_LEVEL_FAMILY);
	g_settings_bind_with_mapping (application->shortcut_settings,
	                              FREE_TEXT_FONT_FAMILY_KEY,
	                              button,
	                              "font-desc",
	                              G_SETTINGS_BIND_DEFAULT,
	                              font_family_get_mapping,
	                              font_family_set_mapping,
	                              NULL,
	                              NULL);
#endif

	adw_preferences_row_set_title (ADW_PREFERENCES_ROW (row), _("Font Family"));
	gtk_widget_set_valign (button, GTK_ALIGN_CENTER);
	adw_action_row_add_suffix (ADW_ACTION_ROW (row), button);
	adw_action_row_set_activatable_widget (ADW_ACTION_ROW (row), button);
	g_settings_bind_writable (application->shortcut_settings,
	                          FREE_TEXT_FONT_FAMILY_KEY,
	                          button,
	                          "sensitive",
	                          FALSE);
	return row;
}

static GtkWidget *
create_free_text_font_size_row (EvApplication *application)
{
	GtkWidget *row = adw_action_row_new ();
	GtkWidget *spin = gtk_spin_button_new_with_range (1., 512., 1.);

	adw_preferences_row_set_title (ADW_PREFERENCES_ROW (row), _("Font Size"));
	adw_action_row_set_subtitle (ADW_ACTION_ROW (row), _("Points"));
	gtk_spin_button_set_digits (GTK_SPIN_BUTTON (spin), 1);
	gtk_widget_set_valign (spin, GTK_ALIGN_CENTER);
	adw_action_row_add_suffix (ADW_ACTION_ROW (row), spin);
	adw_action_row_set_activatable_widget (ADW_ACTION_ROW (row), spin);
	g_settings_bind (application->shortcut_settings,
	                 FREE_TEXT_FONT_SIZE_KEY,
	                 spin,
	                 "value",
	                 G_SETTINGS_BIND_DEFAULT);
	g_settings_bind_writable (application->shortcut_settings,
	                          FREE_TEXT_FONT_SIZE_KEY,
	                          spin,
	                          "sensitive",
	                          FALSE);
	return row;
}

static void
ev_application_preferences_action (GSimpleAction *action,
				   GVariant      *parameter,
				   gpointer       user_data)
{
	EvApplication *application = EV_APPLICATION (user_data);
	GtkWidget *window;
	GtkWidget *page;
	GtkWidget *group;
	GtkWindow *parent = gtk_application_get_active_window (GTK_APPLICATION (application));

	if (application->preferences_window) {
		gtk_window_present (application->preferences_window);
		return;
	}
	window = adw_preferences_window_new ();
	page = adw_preferences_page_new ();
	group = adw_preferences_group_new ();

	gtk_window_set_title (GTK_WINDOW (window), _("Preferences"));
	gtk_window_set_default_size (GTK_WINDOW (window), 520, 480);
	gtk_window_set_application (GTK_WINDOW (window), GTK_APPLICATION (application));
	application->preferences_window = GTK_WINDOW (window);
	g_object_add_weak_pointer (G_OBJECT (window),
	                           (gpointer *) &application->preferences_window);
	if (parent) {
		gtk_window_set_transient_for (GTK_WINDOW (window), parent);
		gtk_window_set_modal (GTK_WINDOW (window), TRUE);
		gtk_window_set_destroy_with_parent (GTK_WINDOW (window), TRUE);
	}

	g_object_set (page,
	              "title", _("Annotations"),
	              "icon-name", "document-edit-symbolic",
	              NULL);
	g_object_set (group,
	              "title", _("Annotation Shortcuts"),
	              "description", _("Use GTK shortcut syntax, such as &lt;Ctrl&gt;U. Press Enter or the Apply button to save; clear a field to disable the shortcut."),
	              NULL);
	adw_preferences_group_add (ADW_PREFERENCES_GROUP (group),
	                           create_shortcut_entry (application, _("Underline"),
	                                                  UNDERLINE_SHORTCUTS_KEY,
	                                                  "win.underline-annotation"));
	adw_preferences_group_add (ADW_PREFERENCES_GROUP (group),
	                           create_shortcut_entry (application, _("Strike Through"),
	                                                  STRIKE_OUT_SHORTCUTS_KEY,
	                                                  "win.strike-out-annotation"));
	adw_preferences_page_add (ADW_PREFERENCES_PAGE (page),
	                          ADW_PREFERENCES_GROUP (group));

	group = adw_preferences_group_new ();
	g_object_set (group,
	              "title", _("Annotation Colors"),
	              "description", _("Choose independent colors for new text markup. Existing annotations keep their saved colors."),
	              NULL);
	adw_preferences_group_add (ADW_PREFERENCES_GROUP (group),
	                           create_annotation_color_row (application,
	                                                        _("Highlight"),
	                                                        HIGHLIGHT_COLOR_KEY,
	                                                        "#f9f06b"));
	adw_preferences_group_add (ADW_PREFERENCES_GROUP (group),
	                           create_annotation_color_row (application,
	                                                        _("Underline"),
	                                                        UNDERLINE_COLOR_KEY,
	                                                        "#62a0ea"));
	adw_preferences_group_add (ADW_PREFERENCES_GROUP (group),
	                           create_annotation_color_row (application,
	                                                        _("Strike Through"),
	                                                        STRIKE_OUT_COLOR_KEY,
	                                                        "#ed333b"));
	adw_preferences_page_add (ADW_PREFERENCES_PAGE (page),
	                          ADW_PREFERENCES_GROUP (group));

	group = adw_preferences_group_new ();
	g_object_set (group,
	              "title", _("Inline Text"),
	              "description", _("Defaults for new text drawn directly on a PDF page. Existing annotations keep their embedded style."),
	              NULL);
	adw_preferences_group_add (ADW_PREFERENCES_GROUP (group),
	                           create_annotation_color_row (application,
	                                                        _("Text Color"),
	                                                        FREE_TEXT_COLOR_KEY,
	                                                        "#000000"));
	adw_preferences_group_add (ADW_PREFERENCES_GROUP (group),
	                           create_free_text_font_family_row (application));
	adw_preferences_group_add (ADW_PREFERENCES_GROUP (group),
	                           create_free_text_font_size_row (application));
	adw_preferences_page_add (ADW_PREFERENCES_PAGE (page),
	                          ADW_PREFERENCES_GROUP (group));
	adw_preferences_window_add (ADW_PREFERENCES_WINDOW (window),
	                            ADW_PREFERENCES_PAGE (page));
	gtk_window_present (GTK_WINDOW (window));
}

#ifdef ENABLE_DBUS
/**
 * ev_display_open_if_needed:
 * @name: the name of the display to be open if it's needed.
 *
 * Search among all the open displays if any of them have the same name as the
 * passed name. If the display isn't found it tries the open it.
 *
 * Returns: a #GdkDisplay of the display with the passed name.
 */
static GdkDisplay *
ev_display_open_if_needed (const gchar *name)
{
	GSList     *displays;
	GSList     *l;
	GdkDisplay *display = NULL;

	displays = gdk_display_manager_list_displays (gdk_display_manager_get ());

	for (l = displays; l != NULL; l = l->next) {
		const gchar *display_name = gdk_display_get_name ((GdkDisplay *) l->data);

                /* The given name might come with the screen number, because GdkAppLaunchContext
                 * uses gdk_screen_make_display_name().
                 */
                if (g_str_has_prefix (name, display_name)) {
			display = l->data;
			break;
		}
	}

	g_slist_free (displays);

	return display != NULL ? display : gdk_display_open (name);
}
#endif

#ifdef ENABLE_DBUS
typedef struct {
	gchar          *uri;
	GdkDisplay     *display;
	EvLinkDest     *dest;
	GWeakRef        target;
	EvWindowRunMode mode;
	gchar          *search_string;
	guint           timestamp;
} EvRegisterDocData;

static void
ev_register_doc_data_free (EvRegisterDocData *data)
{
	if (!data)
		return;

	g_clear_pointer (&data->uri, g_free);
	g_clear_pointer (&data->search_string, g_free);
	g_clear_object (&data->dest);
	g_weak_ref_clear (&data->target);

	g_clear_pointer (&data, g_free);
}

static void
ev_application_open_register_data (EvApplication     *application,
				   EvRegisterDocData *data)
{
	g_autoptr(EvTabbedWindow) target = g_weak_ref_get (&data->target);

	if (target) {
		if (data->display)
			gtk_window_set_display (GTK_WINDOW (target), data->display);
		ev_tabbed_window_open_uri (target, data->uri, data->dest, data->mode,
		                           data->search_string);
		gtk_window_present (GTK_WINDOW (target));
		return;
	}

	_ev_application_open_uri_at_dest (application, data->uri, data->display,
	                                  data->dest, data->mode,
	                                  data->search_string, data->timestamp);
}

static void
on_reload_cb (GObject      *source_object,
	      GAsyncResult *res,
	      gpointer      user_data)
{
	GDBusConnection *connection = G_DBUS_CONNECTION (source_object);
	GVariant        *value;
	GError          *error = NULL;

        g_application_release (g_application_get_default ());

	value = g_dbus_connection_call_finish (connection, res, &error);
	if (value != NULL) {
                g_variant_unref (value);
        } else {
		g_printerr ("Failed to Reload: %s\n", error->message);
		g_error_free (error);
	}
}

static void
on_register_uri_cb (GObject      *source_object,
		    GAsyncResult *res,
		    gpointer      user_data)
{
	GDBusConnection   *connection = G_DBUS_CONNECTION (source_object);
	EvRegisterDocData *data = (EvRegisterDocData *)user_data;
	EvApplication     *application = EV_APP;
	GVariant          *value;
	const gchar       *owner;
	GVariantBuilder    builder;
	GError            *error = NULL;

        g_application_release (G_APPLICATION (application));

	value = g_dbus_connection_call_finish (connection, res, &error);
	if (!value) {
		g_printerr ("Error registering document: %s\n", error->message);
		g_error_free (error);

		ev_application_open_register_data (application, data);
		ev_register_doc_data_free (g_steal_pointer (&data));

		return;
	}

	g_variant_get (value, "(&s)", &owner);

	/* This means that the document wasn't already registered; go
         * ahead with opening it.
         */
	if (owner[0] == '\0') {
                g_variant_unref (value);

		g_hash_table_add (application->registered_uris, g_strdup (data->uri));

		ev_application_open_register_data (application, data);
		ev_register_doc_data_free (g_steal_pointer(&data));

                return;
        }

	/* Already registered */
	g_variant_builder_init (&builder, G_VARIANT_TYPE ("(a{sv}u)"));
	g_variant_builder_open (&builder, G_VARIANT_TYPE ("a{sv}"));
	g_variant_builder_add (&builder, "{sv}", "uri",
	                       g_variant_new_string (data->uri));
        g_variant_builder_add (&builder, "{sv}",
                               "display",
                               g_variant_new_string (gdk_display_get_name (gdk_display_get_default())));
	if (data->dest) {
                switch (ev_link_dest_get_dest_type (data->dest)) {
                case EV_LINK_DEST_TYPE_PAGE_LABEL:
                        g_variant_builder_add (&builder, "{sv}", "page-label",
                                               g_variant_new_string (ev_link_dest_get_page_label (data->dest)));
                        break;
                case EV_LINK_DEST_TYPE_PAGE:
                        g_variant_builder_add (&builder, "{sv}", "page-index",
                                               g_variant_new_uint32 (ev_link_dest_get_page (data->dest)));
                        break;
                case EV_LINK_DEST_TYPE_NAMED:
                        g_variant_builder_add (&builder, "{sv}", "named-dest",
                                               g_variant_new_string (ev_link_dest_get_named_dest (data->dest)));
                        break;
                default:
                        break;
                }
	}
	if (data->search_string) {
                g_variant_builder_add (&builder, "{sv}",
                                       "find-string",
                                       g_variant_new_string (data->search_string));
	}
	if (data->mode != EV_WINDOW_MODE_NORMAL) {
                g_variant_builder_add (&builder, "{sv}",
                                       "mode",
                                       g_variant_new_uint32 (data->mode));
	}
        g_variant_builder_close (&builder);

        g_variant_builder_add (&builder, "u", data->timestamp);

        g_dbus_connection_call (connection,
				owner,
				APPLICATION_DBUS_OBJECT_PATH,
				APPLICATION_DBUS_INTERFACE,
				"Reload",
				g_variant_builder_end (&builder),
				NULL,
				G_DBUS_CALL_FLAGS_NONE,
				-1,
				NULL,
				on_reload_cb,
				NULL);
        g_application_hold (G_APPLICATION (application));
	g_variant_unref (value);
	ev_register_doc_data_free (g_steal_pointer (&data));
}

/*
 * ev_application_register_uri:
 * @application: The instance of the application.
 * @uri: The uri to be opened.
 * @screen: The screen where the link will be shown.
 * @dest: The #EvLinkDest of the document.
 * @mode: The run mode of the window.
 * @search_string: The word or phrase to find in the document.
 * @timestamp: Current time value.
 *
 * Registers @uri with evince-daemon.
 *
 */
static void
ev_application_register_uri (EvApplication  *application,
			     const gchar    *uri,
                             GdkDisplay     *display,
                             EvLinkDest     *dest,
			     EvTabbedWindow *target,
                             EvWindowRunMode mode,
                             const gchar    *search_string,
			     guint           timestamp)
{
	EvRegisterDocData *data;

	/* If connection hasn't been made fall back to opening without D-BUS features */
	if (!application->skeleton) {
		if (target) {
			if (display)
				gtk_window_set_display (GTK_WINDOW (target), display);
			ev_tabbed_window_open_uri (target, uri, dest, mode, search_string);
			gtk_window_present (GTK_WINDOW (target));
		} else {
			_ev_application_open_uri_at_dest (application, uri, display, dest,
			                                  mode, search_string, timestamp);
		}
		return;
	}

	if (g_hash_table_contains (application->registered_uris, uri)) {
		if (target) {
			if (display)
				gtk_window_set_display (GTK_WINDOW (target), display);
			ev_tabbed_window_open_uri (target, uri, dest, mode, search_string);
			gtk_window_present (GTK_WINDOW (target));
		} else {
			_ev_application_open_uri_at_dest (application, uri, display, dest,
			                                  mode, search_string, timestamp);
		}
		return;
	}

	data = g_new0 (EvRegisterDocData, 1);
	data->uri = g_strdup (uri);
	data->display = display;
	data->dest = dest ? g_object_ref (dest) : NULL;
	g_weak_ref_init (&data->target, target);
	data->mode = mode;
	data->search_string = search_string ? g_strdup (search_string) : NULL;
	data->timestamp = timestamp;

        g_dbus_connection_call (g_application_get_dbus_connection (G_APPLICATION (application)),
				EVINCE_DAEMON_SERVICE,
				EVINCE_DAEMON_OBJECT_PATH,
				EVINCE_DAEMON_INTERFACE,
				"RegisterDocument",
				g_variant_new ("(s)", uri),
				G_VARIANT_TYPE ("(s)"),
				G_DBUS_CALL_FLAGS_NONE,
				-1,
				NULL,
				on_register_uri_cb,
				g_steal_pointer (&data));

        g_application_hold (G_APPLICATION (application));
}

static void
ev_application_unregister_uri (EvApplication *application,
			       const gchar   *uri)
{
        GVariant *value;
	GError   *error = NULL;

	if (!uri || !g_hash_table_contains (application->registered_uris, uri))
		return;

	/* This is called from ev_application_shutdown(),
	 * so it's safe to use the sync api
	 */
        value = g_dbus_connection_call_sync (
		g_application_get_dbus_connection (G_APPLICATION (application)),
		EVINCE_DAEMON_SERVICE,
		EVINCE_DAEMON_OBJECT_PATH,
		EVINCE_DAEMON_INTERFACE,
		"UnregisterDocument",
		g_variant_new ("(s)", uri),
		NULL,
		G_DBUS_CALL_FLAGS_NO_AUTO_START,
		-1,
		NULL,
		&error);
        if (value == NULL) {
		g_printerr ("Error unregistering document: %s\n", error->message);
		g_error_free (error);
	} else {
                g_variant_unref (value);
		g_hash_table_remove (application->registered_uris, uri);
	}
}
#endif /* ENABLE_DBUS */

static void
_ev_application_open_uri_at_dest (EvApplication  *application,
				  const gchar    *uri,
				  GdkDisplay     *display,
				  EvLinkDest     *dest,
				  EvWindowRunMode mode,
				  const gchar    *search_string,
				  guint           timestamp)
{
	EvTabbedWindow *tabbed_window = NULL;
	GtkWindow *active;
	GList *windows;

	/* Repeated opens focus the already loaded tab, regardless of which
	 * physical window or split group currently owns it. */
	windows = gtk_application_get_windows (GTK_APPLICATION (application));
	for (GList *l = mode != EV_WINDOW_MODE_NORMAL ? NULL : windows;
	     l; l = l->next) {
		EvWindow *controller;

		if (!EV_IS_TABBED_WINDOW (l->data))
			continue;
		controller = ev_tabbed_window_find_uri (EV_TABBED_WINDOW (l->data), uri);
		if (!controller)
			continue;

		tabbed_window = EV_TABBED_WINDOW (l->data);
		ev_tabbed_window_focus_controller (tabbed_window, controller);
		if (dest || search_string || mode != EV_WINDOW_MODE_NORMAL)
			ev_window_open_uri (controller, uri, dest, mode, search_string);
		gtk_window_present (GTK_WINDOW (tabbed_window));
		return;
	}

	active = gtk_application_get_active_window (GTK_APPLICATION (application));
	if (EV_IS_TABBED_WINDOW (active) && mode == EV_WINDOW_MODE_NORMAL)
		tabbed_window = EV_TABBED_WINDOW (active);
	else if (mode == EV_WINDOW_MODE_NORMAL) {
		/* Wayland focus changes and daemon registration are asynchronous.
		 * Fall back to an existing tab host so opening several files in one
		 * request consistently creates tabs in one physical window. */
		for (GList *l = windows; l; l = l->next) {
			if (EV_IS_TABBED_WINDOW (l->data)) {
				tabbed_window = EV_TABBED_WINDOW (l->data);
				break;
			}
		}
	}

	/* Presentation/fullscreen requests get a dedicated physical window so
	 * they never disrupt an existing split workspace. */
	if (!tabbed_window)
		tabbed_window = ev_tabbed_window_new ();

	if (display)
		gtk_window_set_display (GTK_WINDOW (tabbed_window), display);
	ev_tabbed_window_open_uri (tabbed_window, uri, dest, mode, search_string);
	gtk_window_present (GTK_WINDOW (tabbed_window));
}

/**
 * ev_application_open_uri_at_dest:
 * @application: The instance of the application.
 * @uri: The uri to be opened.
 * @display: The display where the link will be shown.
 * @dest: The #EvLinkDest of the document.
 * @mode: The run mode of the window.
 * @search_string: The word or phrase to find in the document.
 * @timestamp: Current time value.
 */
static void
ev_application_dispatch_open (EvApplication  *application,
			      const gchar    *uri,
			      GdkDisplay     *display,
			      EvLinkDest     *dest,
			      EvWindowRunMode mode,
			      const gchar    *search_string,
			      guint           timestamp,
			      const gchar    *batch_token)
{
	g_autoptr(EvTabbedWindow) target = NULL;

	target = ev_application_take_open_batch_target (application, batch_token);
	if (!ev_file_is_local_uri (uri)) {
		ev_application_launch_external_uri (uri, display, timestamp);
		return;
	}

#ifdef ENABLE_DBUS
	ev_application_register_uri (application, uri, display, dest, target, mode,
	                             search_string, timestamp);
#else
	if (target) {
		if (display)
			gtk_window_set_display (GTK_WINDOW (target), display);
		ev_tabbed_window_open_uri (target, uri, dest, mode, search_string);
		gtk_window_present (GTK_WINDOW (target));
	} else {
		_ev_application_open_uri_at_dest (application, uri, display, dest, mode,
		                                  search_string, timestamp);
	}
#endif
}

static void
ev_application_launch_external_uri (const char *uri,
				    GdkDisplay *display,
				    guint       timestamp)
{
	g_autoptr(GAppLaunchContext) context = NULL;
	g_autoptr(GError) error = NULL;

	if (display) {
		GdkAppLaunchContext *gdk_context;

		gdk_context = gdk_display_get_app_launch_context (display);
		gdk_app_launch_context_set_timestamp (gdk_context, timestamp);
		context = G_APP_LAUNCH_CONTEXT (gdk_context);
	}

	/* Opening a URL is allowed, but the viewer must not fetch it. Delegate it
	 * to the user's registered external application instead. */
	if (!g_app_info_launch_default_for_uri (uri, context, &error))
		g_warning ("Unable to open external URI: %s", error->message);
}

void
ev_application_open_uri_at_dest (EvApplication  *application,
				 const char     *uri,
				 GdkDisplay     *display,
				 EvLinkDest     *dest,
				 EvWindowRunMode mode,
				 const gchar    *search_string,
				 guint           timestamp)
{
	const gchar *batch_token = NULL;

	g_return_if_fail (uri != NULL);

	if (application->outgoing_batch_remaining > 0)
		batch_token = application->outgoing_batch_token;
	if (!ev_file_is_local_uri (uri)) {
		ev_application_launch_external_uri (uri, display, timestamp);
		if (batch_token)
			ev_application_consume_outgoing_batch (application);
		return;
	}

	if (g_application_get_is_remote (G_APPLICATION (application))) {
		GVariant *request;

		request = g_variant_ref_sink (ev_application_build_open_request (uri, display, dest,
		                                                                  mode, search_string,
		                                                                  timestamp,
		                                                                  batch_token));
		g_action_group_activate_action (G_ACTION_GROUP (application),
		                                "open-request",
		                                request);
		g_variant_unref (request);
	} else {
		ev_application_dispatch_open (application, uri, display, dest, mode,
		                              search_string, timestamp, batch_token);
	}

	if (batch_token)
		ev_application_consume_outgoing_batch (application);
}

void
ev_application_new_window (EvApplication *application,
			   GdkDisplay    *display,
			   guint32        timestamp)
{
	if (g_application_get_is_remote (G_APPLICATION (application))) {
		g_action_group_activate_action (G_ACTION_GROUP (application), "new-window", NULL);
		return;
	}

	ev_application_create_tabbed_window (application, display);
}

void
ev_application_new_window_for_files (EvApplication *application,
				     GdkDisplay    *display,
				     guint32        timestamp,
				     guint          n_files)
{
	EvTabbedWindow *window;

	g_return_if_fail (n_files > 0);
	ev_application_begin_outgoing_batch (application, n_files);

	if (g_application_get_is_remote (G_APPLICATION (application))) {
		g_action_group_activate_action (G_ACTION_GROUP (application),
		                                "new-window-for-files",
		                                g_variant_new ("(su)",
		                                               application->outgoing_batch_token,
		                                               n_files));
		return;
	}

	window = ev_application_create_tabbed_window (application, display);
	ev_application_add_open_batch (application,
	                               application->outgoing_batch_token,
	                               window, n_files);
}

/**
 * ev_application_open_recent_view:
 * @application: The instance of the application.
 *
 * Creates a new window showing the recent view
 */
void
ev_application_open_recent_view (EvApplication *application,
                                 GdkDisplay    *display)
{
	EvTabbedWindow *new_window;

	if (g_application_get_is_remote (G_APPLICATION (application))) {
		g_action_group_activate_action (G_ACTION_GROUP (application), "new-window", NULL);
		return;
	}

	new_window = ev_tabbed_window_new ();

	if (display)
		gtk_window_set_display (GTK_WINDOW (new_window), display);

	gtk_window_present (GTK_WINDOW (new_window));
}

#ifdef ENABLE_DBUS
static void
append_controller_dbus_path (gpointer controller,
			     gpointer user_data)
{
	GPtrArray *paths = user_data;
	const gchar *path = ev_window_get_dbus_object_path (EV_WINDOW (controller));

	if (path)
		g_ptr_array_add (paths, (gpointer) path);
}

static gboolean
handle_get_window_list_cb (EvEvinceApplication   *object,
                           GDBusMethodInvocation *invocation,
                           EvApplication         *application)
{
        GList     *windows, *l;
        GPtrArray *paths;

        paths = g_ptr_array_new ();

	windows = gtk_application_get_windows (GTK_APPLICATION (application));
	for (l = windows; l; l = g_list_next (l)) {
		if (EV_IS_TABBED_WINDOW (l->data))
			ev_tabbed_window_foreach_tab (EV_TABBED_WINDOW (l->data),
			                               append_controller_dbus_path, paths);
		else if (EV_IS_WINDOW (l->data))
			append_controller_dbus_path (l->data, paths);
	}

        g_ptr_array_add (paths, NULL);
        ev_evince_application_complete_get_window_list (object, invocation,
                                                        (const char * const *) paths->pdata);

        g_ptr_array_free (paths, TRUE);

        return TRUE;
}

static gboolean
handle_reload_cb (EvEvinceApplication   *object,
                  GDBusMethodInvocation *invocation,
                  GVariant              *args,
                  guint                  timestamp,
                  EvApplication         *application)
{
        GVariantIter     iter;
        const gchar     *key;
        GVariant        *value;
        GdkDisplay      *display = NULL;
        EvLinkDest      *dest = NULL;
        EvWindowRunMode  mode = EV_WINDOW_MODE_NORMAL;
	const gchar     *search_string = NULL;
	const gchar     *uri = NULL;
	g_autofree gchar *fallback_uri = NULL;
	EvTabbedWindow  *target_window = NULL;
	EvWindow        *target_controller = NULL;

        g_variant_iter_init (&iter, args);

        while (g_variant_iter_loop (&iter, "{&sv}", &key, &value)) {
		if (strcmp (key, "uri") == 0 && g_variant_classify (value) == G_VARIANT_CLASS_STRING) {
			uri = g_variant_get_string (value, NULL);
		} else if (strcmp (key, "display") == 0 && g_variant_classify (value) == G_VARIANT_CLASS_STRING) {
                        display = ev_display_open_if_needed (g_variant_get_string (value, NULL));
                } else if (strcmp (key, "mode") == 0 && g_variant_classify (value) == G_VARIANT_CLASS_UINT32) {
                        mode = g_variant_get_uint32 (value);
                } else if (strcmp (key, "page-label") == 0 && g_variant_classify (value) == G_VARIANT_CLASS_STRING) {
                        dest = ev_link_dest_new_page_label (g_variant_get_string (value, NULL));
                } else if (strcmp (key, "named-dest") == 0 && g_variant_classify (value) == G_VARIANT_CLASS_STRING) {
                        dest = ev_link_dest_new_named (g_variant_get_string (value, NULL));
                } else if (strcmp (key, "page-index") == 0 && g_variant_classify (value) == G_VARIANT_CLASS_UINT32) {
                        dest = ev_link_dest_new_page (g_variant_get_uint32 (value));
                } else if (strcmp (key, "find-string") == 0 && g_variant_classify (value) == G_VARIANT_CLASS_STRING) {
                        search_string = g_variant_get_string (value, NULL);
                }
        }

	/* Older callers did not include the URI.  In that case reload the active
	 * tab, while newer callers can address a specific document in any tab. */
	if (!uri) {
		GtkWindow *active = gtk_application_get_active_window (GTK_APPLICATION (application));

		if (EV_IS_TABBED_WINDOW (active)) {
			target_window = EV_TABBED_WINDOW (active);
			target_controller = ev_tabbed_window_get_active_controller (target_window);
			if (target_controller) {
				fallback_uri = g_strdup (ev_window_get_uri (target_controller));
				uri = fallback_uri;
			}
		}
	}

	if (uri && !target_controller) {
		GList *windows = gtk_application_get_windows (GTK_APPLICATION (application));

		for (GList *l = windows; l; l = l->next) {
			if (!EV_IS_TABBED_WINDOW (l->data))
				continue;
			target_controller = ev_tabbed_window_find_uri (EV_TABBED_WINDOW (l->data), uri);
			if (target_controller) {
				target_window = EV_TABBED_WINDOW (l->data);
				break;
			}
		}
	}

	if (uri && target_controller) {
		ev_tabbed_window_focus_controller (target_window, target_controller);
		ev_window_open_uri (target_controller, uri, dest, mode, search_string);
		gtk_window_present (GTK_WINDOW (target_window));
	} else if (uri) {
		_ev_application_open_uri_at_dest (application, uri, display, dest,
		                                  mode, search_string, timestamp);
	}

        if (dest)
                g_object_unref (dest);

        ev_evince_application_complete_reload (object, invocation);

        return TRUE;
}
#endif /* ENABLE_DBUS */

void
ev_application_open_uri_list (EvApplication *application,
			      GListModel    *files,
			      GdkDisplay    *display,
			      guint          timestamp)
{
	guint pos = 0;

	while (TRUE) {
		g_autoptr(GFile) file = g_list_model_get_item (files, pos++);
		g_autofree char *uri = NULL;

		if (!file)
			break;
		uri = g_file_get_uri (file);
		if (!uri)
			continue;

		ev_application_open_uri_at_dest (application, uri,
						 display, NULL, 0, NULL,
						 timestamp);
	}
}

static void
ev_application_startup (GApplication *gapplication)
{
        const gchar *action_accels[] = {
	  "win.new-tab",                "<Ctrl>T", NULL,
	  "app.reopen-closed-tab",      "<Ctrl><Shift>T", NULL,
	  "win.close-window",           "<Ctrl><Shift>W", NULL,
	  "win.next-tab",               "<Ctrl>Tab", "<Ctrl>Page_Down", NULL,
	  "win.previous-tab",           "<Ctrl><Shift>Tab", "<Ctrl>Page_Up", NULL,
	  "win.split-right",            "<Ctrl><Shift>E", NULL,
	  "win.split-down",             "<Ctrl><Alt>D", NULL,
	  "win.close-split",            "<Ctrl><Alt>U", NULL,
	  "win.focus-other-pane",       "F6", NULL,
          "win.open",                   "<Ctrl>O", NULL,
          "win.open-copy",              "<Ctrl>N", NULL,
          "win.save-as",                "<Ctrl>S", NULL,
          "win.print",                  "<Ctrl>P", NULL,
          "win.show-properties",        "<alt>Return", NULL,
          "win.copy",                   "<Ctrl>C", "<Ctrl>Insert", NULL,
          "win.select-all",             "<Ctrl>A", NULL,
          "win.add-bookmark",           "<Ctrl>D", NULL,
          "win.delete-bookmark",        "<Ctrl><Shift>D", NULL,
          "win.close",                  "<Ctrl>W", NULL,
          "win.escape",                 "Escape", NULL,
          "win.find-next",              "<Ctrl>G", "F3", NULL,
          "win.find-previous",          "<Ctrl><Shift>G", "<Shift>F3", NULL,
          "win.select-page",            "<Ctrl>L", NULL,
          "win.go-backwards",           "<Shift>Page_Up", NULL,
          "win.go-forward",             "<Shift>Page_Down", NULL,
          "win.go-back-history",        "<alt>Left", "<alt>P", "Back", NULL,
          "win.go-forward-history",     "<alt>Right", "<alt>N", "Forward", NULL,
          "win.default-zoom",           "<Ctrl>0", "<Ctrl>KP_0", NULL,
          "win.toggle-menu",            "F10", NULL,
          "win.caret-navigation",       "F7", NULL,
          "win.show-side-pane",         "F9", NULL,
          "win.fullscreen",             "F11", NULL,
          "win.presentation",           "F5", "<Shift>F5", NULL,
          "win.rotate-left",            "<Ctrl>Left", NULL,
          "win.rotate-right",           "<Ctrl>Right", NULL,
          "win.inverted-colors",        "<Ctrl>I", NULL,
          "win.reload",                 "<Ctrl>R", NULL,
          "win.highlight-annotation",   "<Ctrl>H", NULL,
          "win.help",                   "F1", NULL,
          "win.about",                  NULL, NULL,
          NULL
        };

        EvApplication *application = EV_APPLICATION (gapplication);
        const gchar **it;

	g_application_set_resource_base_path (gapplication, "/org/gnome/evince");

        G_APPLICATION_CLASS (ev_application_parent_class)->startup (gapplication);
	g_action_map_add_action_entries (G_ACTION_MAP (application),
	                                 application_actions,
	                                 G_N_ELEMENTS (application_actions),
	                                 application);
	ev_application_update_reopen_action (application);

        for (it = action_accels; it[0]; it += g_strv_length ((gchar **)it) + 1)
                gtk_application_set_accels_for_action (GTK_APPLICATION (application), it[0], &it[1]);

	application->shortcut_settings = g_settings_new (EV_SETTINGS_SCHEMA);
	g_signal_connect (application->shortcut_settings,
	                  "changed::" UNDERLINE_SHORTCUTS_KEY,
	                  G_CALLBACK (annotation_shortcuts_changed_cb), application);
	g_signal_connect (application->shortcut_settings,
	                  "changed::" STRIKE_OUT_SHORTCUTS_KEY,
	                  G_CALLBACK (annotation_shortcuts_changed_cb), application);
	ev_application_apply_annotation_shortcuts (application);
}

static void
ev_application_shutdown (GApplication *gapplication)
{
        EvApplication *application = EV_APPLICATION (gapplication);

	g_clear_pointer (&application->outgoing_batch_token, g_free);
	application->outgoing_batch_remaining = 0;
	g_clear_pointer (&application->open_batches, g_hash_table_unref);
	g_clear_pointer (&application->closed_tabs, ev_closed_tabs_free);

#ifdef ENABLE_DBUS
	if (application->registered_uris) {
		g_autoptr(GList) uris = g_hash_table_get_keys (application->registered_uris);

		for (GList *l = uris; l; l = l->next)
			ev_application_unregister_uri (application, l->data);
		g_clear_pointer (&application->registered_uris, g_hash_table_unref);
	}
#endif
	g_clear_pointer (&application->uri, g_free);
	g_clear_object (&application->shortcut_settings);

	g_clear_pointer (&application->dot_dir, g_free);

        G_APPLICATION_CLASS (ev_application_parent_class)->shutdown (gapplication);
}

static void
ev_application_activate (GApplication *gapplication)
{
        EvApplication *application = EV_APPLICATION (gapplication);
	GtkWindow *active;
	GList *windows, *l;

	active = gtk_application_get_active_window (GTK_APPLICATION (application));
	if (active) {
		gtk_window_present (active);
		return;
	}

        windows = gtk_application_get_windows (GTK_APPLICATION (application));
        for (l = windows; l != NULL; l = l->next) {
		if (EV_IS_TABBED_WINDOW (l->data)) {
			gtk_window_present (GTK_WINDOW (l->data));
			return;
		}
	}
}

#ifdef ENABLE_DBUS
static gboolean
ev_application_dbus_register (GApplication    *gapplication,
                              GDBusConnection *connection,
                              const gchar     *object_path,
                              GError         **error)
{
        EvApplication *application = EV_APPLICATION (gapplication);
        EvEvinceApplication *skeleton;

        if (!G_APPLICATION_CLASS (ev_application_parent_class)->dbus_register (gapplication,
                                                                               connection,
                                                                               object_path,
                                                                               error))
                return FALSE;

        skeleton = ev_evince_application_skeleton_new ();
        if (!g_dbus_interface_skeleton_export (G_DBUS_INTERFACE_SKELETON (skeleton),
                                               connection,
                                               APPLICATION_DBUS_OBJECT_PATH,
                                               error)) {
                g_object_unref (skeleton);

                return FALSE;
        }

        application->skeleton = skeleton;
        g_signal_connect (skeleton, "handle-get-window-list",
                          G_CALLBACK (handle_get_window_list_cb),
                          application);
        g_signal_connect (skeleton, "handle-reload",
                          G_CALLBACK (handle_reload_cb),
                          application);
        return TRUE;
}

static void
ev_application_dbus_unregister (GApplication    *gapplication,
                                GDBusConnection *connection,
                                const gchar     *object_path)
{
        EvApplication *application = EV_APPLICATION (gapplication);

        if (application->skeleton != NULL) {
                g_dbus_interface_skeleton_unexport (G_DBUS_INTERFACE_SKELETON (application->skeleton));
		g_clear_object (&application->skeleton);
        }

        G_APPLICATION_CLASS (ev_application_parent_class)->dbus_unregister (gapplication,
                                                                            connection,
                                                                            object_path);
}

#endif /* ENABLE_DBUS */

static void
ev_application_class_init (EvApplicationClass *ev_application_class)
{
        GApplicationClass *g_application_class = G_APPLICATION_CLASS (ev_application_class);

        g_application_class->startup = ev_application_startup;
        g_application_class->activate = ev_application_activate;
        g_application_class->shutdown = ev_application_shutdown;

#ifdef ENABLE_DBUS
        g_application_class->dbus_register = ev_application_dbus_register;
        g_application_class->dbus_unregister = ev_application_dbus_unregister;
#endif
}

static void
ev_application_init (EvApplication *ev_application)
{
        ev_application->dot_dir = g_build_filename (g_get_user_config_dir (),
                                                    "evince", NULL);
	ev_application->open_batches =
		g_hash_table_new_full (g_str_hash, g_str_equal, g_free,
		                       (GDestroyNotify) ev_open_batch_free);
	ev_application->closed_tabs = ev_closed_tabs_new (10);
#ifdef ENABLE_DBUS
	ev_application->registered_uris = g_hash_table_new_full (g_str_hash, g_str_equal,
	                                                        g_free, NULL);
#endif
}

void
ev_application_record_closed_tab (EvApplication *application,
	                          const char    *uri,
	                          gboolean       secondary_pane)
{
	g_return_if_fail (EV_IS_APPLICATION (application));
	if (!ev_file_is_local_uri (uri))
		return;

	ev_closed_tabs_push (
		application->closed_tabs, uri,
		secondary_pane ? EV_CLOSED_TAB_SECONDARY_PANE :
		                 EV_CLOSED_TAB_PRIMARY_PANE);
	ev_application_update_reopen_action (application);
}

gboolean
ev_application_has_window (EvApplication *application)
{
	GList *l, *windows;

	windows = gtk_application_get_windows (GTK_APPLICATION (application));
	for (l = windows; l != NULL; l = l->next) {
		if (EV_IS_TABBED_WINDOW (l->data))
			return TRUE;
	}

	return FALSE;
}

guint
ev_application_get_n_windows (EvApplication *application)
{
        GList *l, *windows;
        guint retval = 0;

	windows = gtk_application_get_windows (GTK_APPLICATION (application));
	for (l = windows; l != NULL; l = l->next) {
		if (EV_IS_TABBED_WINDOW (l->data))
			retval++;
	}

	return retval;
}

const gchar *
ev_application_get_uri (EvApplication *application)
{
	return application->uri;
}

/**
 * ev_application_clear_uri:
 * @application: The instance of the application.
 *
 * This unregisters current uri and clears it so that another document
 * can be opened in this instance. E.g. after cancelled password dialog
 * in recent view.
 */
void
ev_application_clear_uri (EvApplication *application)
{
	g_clear_pointer (&application->uri, g_free);
}

const gchar *
ev_application_get_dot_dir (EvApplication *application,
                            gboolean create)
{
        if (create)
                g_mkdir_with_parents (application->dot_dir, 0700);

	return application->dot_dir;
}
