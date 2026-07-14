/* ev-annotations-toolbar.c
 *  this file is part of evince, a gnome document viewer
 *
 * Copyright (C) 2015 Carlos Garcia Campos  <carlosgc@gnome.org>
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
 * Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA 02111-1307, USA.
 */

#include "config.h"

#include "ev-annotations-toolbar.h"
#include <evince-document.h>
#include <glib/gi18n.h>

enum {
        BEGIN_ADD_ANNOT,
        BEGIN_ADD_TEXT_MARKUP_ANNOT,
        CANCEL_ADD_ANNOT,
        N_SIGNALS
};

struct _EvAnnotationsToolbar {
	GtkBox base_instance;

        GtkWidget *text_button;
        GtkWidget *highlight_button;
        GtkWidget *underline_button;
        GtkWidget *strike_out_button;
};

static guint signals[N_SIGNALS];

G_DEFINE_TYPE (EvAnnotationsToolbar, ev_annotations_toolbar, GTK_TYPE_BOX)

static void
ev_annotations_toolbar_annot_button_toggled (GtkWidget            *button,
                                             EvAnnotationsToolbar *toolbar)
{
        EvAnnotationType annot_type;
        EvAnnotationTextMarkupType markup_type;
        gboolean cancel_previous = FALSE;
        guint i;
        GtkWidget *buttons[] = {
                toolbar->text_button,
                toolbar->highlight_button,
                toolbar->underline_button,
                toolbar->strike_out_button,
        };

        if (!gtk_toggle_button_get_active (GTK_TOGGLE_BUTTON (button))) {
                g_signal_emit (toolbar, signals[CANCEL_ADD_ANNOT], 0, NULL);
                return;
        }

        for (i = 0; i < G_N_ELEMENTS (buttons); i++) {
                if (buttons[i] == button ||
                    !gtk_toggle_button_get_active (GTK_TOGGLE_BUTTON (buttons[i])))
                        continue;

                g_signal_handlers_block_by_func (buttons[i],
                                                 ev_annotations_toolbar_annot_button_toggled,
                                                 toolbar);
                gtk_toggle_button_set_active (GTK_TOGGLE_BUTTON (buttons[i]), FALSE);
                g_signal_handlers_unblock_by_func (buttons[i],
                                                   ev_annotations_toolbar_annot_button_toggled,
                                                   toolbar);
                cancel_previous = TRUE;
        }

        if (cancel_previous)
                g_signal_emit (toolbar, signals[CANCEL_ADD_ANNOT], 0, NULL);

	if (button == toolbar->text_button) {
		annot_type = EV_ANNOTATION_TYPE_FREE_TEXT;
                g_signal_emit (toolbar, signals[BEGIN_ADD_ANNOT], 0, annot_type);
                return;
        } else if (button == toolbar->highlight_button) {
                markup_type = EV_ANNOTATION_TEXT_MARKUP_HIGHLIGHT;
        } else if (button == toolbar->underline_button) {
                markup_type = EV_ANNOTATION_TEXT_MARKUP_UNDERLINE;
        } else if (button == toolbar->strike_out_button) {
                markup_type = EV_ANNOTATION_TEXT_MARKUP_STRIKE_OUT;
        } else {
                g_assert_not_reached ();
        }

        g_signal_emit (toolbar, signals[BEGIN_ADD_TEXT_MARKUP_ANNOT], 0, markup_type);
}

static gboolean
ev_annotations_toolbar_toggle_button_if_active (EvAnnotationsToolbar *toolbar,
                                                GtkToggleButton      *button)
{
        if (!gtk_toggle_button_get_active (button))
                return FALSE;

        g_signal_handlers_block_by_func (button,
                                         ev_annotations_toolbar_annot_button_toggled,
                                         toolbar);
        gtk_toggle_button_set_active (button, FALSE);
        g_signal_handlers_unblock_by_func (button,
                                           ev_annotations_toolbar_annot_button_toggled,
                                           toolbar);

        return TRUE;
}

static GtkWidget *
ev_annotations_toolbar_create_toggle_button (EvAnnotationsToolbar *toolbar,
                                             const gchar          *label,
                                             const gchar          *icon_name,
                                             const gchar          *css_class,
                                             const gchar          *tooltip)
{
        GtkWidget *button = GTK_WIDGET (gtk_toggle_button_new ());

        gtk_widget_set_tooltip_text (button, tooltip);

	if (label)
                gtk_button_set_label (GTK_BUTTON (button), label);

        if (icon_name)
                gtk_button_set_icon_name (GTK_BUTTON (button), icon_name);

	/* For some reason adding text-button class to the GtkToogleButton makes the button smaller */
	gtk_widget_add_css_class(button, "text-button");
	gtk_widget_add_css_class (button, "annot-pill");
	gtk_widget_add_css_class (button, css_class);
        g_signal_connect (button, "toggled",
                          G_CALLBACK (ev_annotations_toolbar_annot_button_toggled),
                          toolbar);

        return button;
}

static void
ev_annotations_toolbar_init (EvAnnotationsToolbar *toolbar)
{
        gtk_orientable_set_orientation (GTK_ORIENTABLE (toolbar), GTK_ORIENTATION_HORIZONTAL);

	gtk_widget_add_css_class (GTK_WIDGET (toolbar), "ev-annot-toolbar");
	gtk_box_set_spacing (GTK_BOX (toolbar), 6);
	gtk_widget_set_margin_start (GTK_WIDGET (toolbar), 6);
	gtk_widget_set_margin_end (GTK_WIDGET (toolbar), 6);
	gtk_widget_set_margin_top (GTK_WIDGET (toolbar), 4);
	gtk_widget_set_margin_bottom (GTK_WIDGET (toolbar), 4);

	        /* Use a text label until we have:
         *   1. More buttons in the toolbar (lack of space)
         *   2. Clear icons for an action.
         */
        toolbar->text_button = ev_annotations_toolbar_create_toggle_button (toolbar,
	                                                                            _("Text"),
	                                                                            NULL,
	                                                                            "annot-tool-text",
	                                                                            _("Add text directly to the page"));
        gtk_box_append (GTK_BOX(toolbar), toolbar->text_button);

        toolbar->highlight_button = ev_annotations_toolbar_create_toggle_button (toolbar,
                                                                                 _("Highlight"),
                                                                                 NULL,
                                                                                 "annot-tool-highlight",
                                                                                 _("Add highlight annotation"));

        gtk_box_append (GTK_BOX (toolbar), toolbar->highlight_button);

        toolbar->underline_button = ev_annotations_toolbar_create_toggle_button (toolbar,
                                                                                 _("Underline"),
                                                                                 NULL,
                                                                                 "annot-tool-underline",
                                                                                 _("Add underline annotation"));
        gtk_box_append (GTK_BOX (toolbar), toolbar->underline_button);

        toolbar->strike_out_button = ev_annotations_toolbar_create_toggle_button (toolbar,
                                                                                  _("Strike"),
                                                                                  NULL,
                                                                                  "annot-tool-strike",
                                                                                  _("Add strike through annotation"));
        gtk_box_append (GTK_BOX (toolbar), toolbar->strike_out_button);
}

static void
ev_annotations_toolbar_class_init (EvAnnotationsToolbarClass *klass)
{
        GObjectClass *g_object_class = G_OBJECT_CLASS (klass);

        signals[BEGIN_ADD_ANNOT] =
                g_signal_new ("begin-add-annot",
                              G_TYPE_FROM_CLASS (g_object_class),
                              G_SIGNAL_RUN_LAST,
                              0,
                              NULL, NULL,
                              g_cclosure_marshal_VOID__ENUM,
                              G_TYPE_NONE, 1,
                              EV_TYPE_ANNOTATION_TYPE);

        signals[BEGIN_ADD_TEXT_MARKUP_ANNOT] =
                g_signal_new ("begin-add-text-markup-annot",
                              G_TYPE_FROM_CLASS (g_object_class),
                              G_SIGNAL_RUN_LAST,
                              0,
                              NULL, NULL,
                              g_cclosure_marshal_VOID__ENUM,
                              G_TYPE_NONE, 1,
                              EV_TYPE_ANNOTATION_TEXT_MARKUP_TYPE);

        signals[CANCEL_ADD_ANNOT] =
                g_signal_new ("cancel-add-annot",
                              G_TYPE_FROM_CLASS (g_object_class),
                              G_SIGNAL_RUN_LAST,
                              0,
                              NULL, NULL,
                              g_cclosure_marshal_VOID__VOID,
                              G_TYPE_NONE, 0,
                              G_TYPE_NONE);
}

GtkWidget *
ev_annotations_toolbar_new (void)
{
	return GTK_WIDGET (g_object_new (EV_TYPE_ANNOTATIONS_TOOLBAR, NULL));
}

void
ev_annotations_toolbar_add_annot_finished (EvAnnotationsToolbar *toolbar)
{
        g_return_if_fail (EV_IS_ANNOTATIONS_TOOLBAR (toolbar));

        if (ev_annotations_toolbar_toggle_button_if_active (toolbar, GTK_TOGGLE_BUTTON (toolbar->text_button)))
                return;

        if (ev_annotations_toolbar_toggle_button_if_active (toolbar, GTK_TOGGLE_BUTTON (toolbar->highlight_button)))
                return;
        if (ev_annotations_toolbar_toggle_button_if_active (toolbar, GTK_TOGGLE_BUTTON (toolbar->underline_button)))
                return;

        ev_annotations_toolbar_toggle_button_if_active (toolbar, GTK_TOGGLE_BUTTON (toolbar->strike_out_button));
}
