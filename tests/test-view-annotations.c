#include <cairo-pdf.h>
#include <evince-document.h>
#include <evince-view.h>
#include <glib/gstdio.h>
#include <gtk/gtk.h>

static void
create_pdf (const char *path)
{
	cairo_surface_t *surface = cairo_pdf_surface_create (path, 612, 792);
	cairo_t *cr = cairo_create (surface);

	cairo_select_font_face (cr, "Sans", CAIRO_FONT_SLANT_NORMAL,
	                        CAIRO_FONT_WEIGHT_NORMAL);
	cairo_set_font_size (cr, 20);
	cairo_move_to (cr, 72, 100);
	cairo_show_text (cr, "selected text annotation test");
	cairo_show_page (cr);
	cairo_destroy (cr);
	cairo_surface_destroy (surface);
}

static void
iterate_until_allocated (GtkWidget *widget)
{
	for (int i = 0; i < 100 && gtk_widget_get_width (widget) < 100; i++) {
		while (g_main_context_iteration (NULL, FALSE))
			;
		g_usleep (10000);
	}
	g_assert_cmpint (gtk_widget_get_width (widget), >, 100);
}

static void
annotation_added_cb (EvView       *view,
	             EvAnnotation *annotation,
	             int          *count)
{
	g_assert_true (EV_IS_ANNOTATION_TEXT_MARKUP (annotation));
	(*count)++;
}

static void
assert_scroll_controller_enabled (EvView *view)
{
	g_autoptr(GListModel) controllers =
		gtk_widget_observe_controllers (GTK_WIDGET (view));
	gboolean found = FALSE;

	for (guint i = 0; i < g_list_model_get_n_items (controllers); i++) {
		g_autoptr(GObject) controller = g_list_model_get_item (controllers, i);
		GtkEventControllerScrollFlags flags;

		if (!GTK_IS_EVENT_CONTROLLER_SCROLL (controller))
			continue;

		flags = gtk_event_controller_scroll_get_flags (
			GTK_EVENT_CONTROLLER_SCROLL (controller));
		if ((flags & GTK_EVENT_CONTROLLER_SCROLL_BOTH_AXES) ==
		    GTK_EVENT_CONTROLLER_SCROLL_BOTH_AXES) {
			found = TRUE;
			break;
		}
	}

	g_assert_true (found);
}

int
main (int argc, char **argv)
{
	g_autofree char *tmp_dir = NULL;
	g_autofree char *input_path = NULL;
	g_autofree char *output_path = NULL;
	g_autofree char *input_uri = NULL;
	g_autofree char *output_uri = NULL;
	g_autoptr(GError) error = NULL;
	g_autoptr(EvDocument) document = NULL;
	g_autoptr(EvDocument) reloaded = NULL;
	g_autoptr(EvPage) reloaded_page = NULL;
	EvDocumentModel *model;
	EvView *view;
	GtkWidget *scroller;
	GtkWidget *window;
	EvMappingList *annotations;
	EvAnnotationTextMarkupType types[] = {
		EV_ANNOTATION_TEXT_MARKUP_HIGHLIGHT,
		EV_ANNOTATION_TEXT_MARKUP_UNDERLINE,
		EV_ANNOTATION_TEXT_MARKUP_STRIKE_OUT,
	};
	GdkRGBA colors[] = {
		{ 0.95, 0.75, 0.10, 1.0 },
		{ 0.15, 0.55, 0.90, 1.0 },
		{ 0.90, 0.20, 0.30, 1.0 },
	};
	int added = 0;
	int found[3] = { 0 };

	if (!gtk_init_check ())
		return 77;

	tmp_dir = g_dir_make_tmp ("evince-view-annotation-test-XXXXXX", &error);
	g_assert_no_error (error);
	input_path = g_build_filename (tmp_dir, "input.pdf", NULL);
	output_path = g_build_filename (tmp_dir, "output.pdf", NULL);
	create_pdf (input_path);
	g_assert_true (ev_init ());
	input_uri = g_filename_to_uri (input_path, NULL, &error);
	g_assert_no_error (error);
	document = ev_document_factory_get_document_full (input_uri,
	                                                  EV_DOCUMENT_LOAD_FLAG_NO_CACHE,
	                                                  &error);
	g_assert_no_error (error);
	g_assert_nonnull (document);

	model = ev_document_model_new_with_document (document);
	view = ev_view_new ();
	assert_scroll_controller_enabled (view);
	ev_view_set_model (view, model);
	g_signal_connect (view, "annot-added", G_CALLBACK (annotation_added_cb), &added);
	scroller = gtk_scrolled_window_new ();
	gtk_scrolled_window_set_child (GTK_SCROLLED_WINDOW (scroller), GTK_WIDGET (view));
	window = gtk_window_new ();
	gtk_window_set_default_size (GTK_WINDOW (window), 800, 600);
	gtk_window_set_child (GTK_WINDOW (window), scroller);
	gtk_window_present (GTK_WINDOW (window));
	iterate_until_allocated (GTK_WIDGET (view));

	g_assert_cmpint (ev_view_get_interaction_mode (view), ==,
	                 EV_VIEW_INTERACTION_MODE_TEXT);
	ev_view_set_interaction_mode (view, EV_VIEW_INTERACTION_MODE_HAND);
	g_assert_cmpint (ev_view_get_interaction_mode (view), ==,
	                 EV_VIEW_INTERACTION_MODE_HAND);
	ev_view_set_interaction_mode (view, EV_VIEW_INTERACTION_MODE_POINTER);
	g_assert_cmpint (ev_view_get_interaction_mode (view), ==,
	                 EV_VIEW_INTERACTION_MODE_POINTER);
	ev_view_set_interaction_mode (view, EV_VIEW_INTERACTION_MODE_TEXT);
	ev_view_select_all (view);
	g_assert_true (ev_view_has_selection (view));
	ev_view_set_interaction_mode (view, EV_VIEW_INTERACTION_MODE_HAND);
	g_assert_false (ev_view_has_selection (view));
	ev_view_set_interaction_mode (view, EV_VIEW_INTERACTION_MODE_TEXT);

	for (guint i = 0; i < G_N_ELEMENTS (types); i++) {
		ev_view_set_text_markup_annotation_color (view, types[i], &colors[i]);
		ev_view_select_all (view);
		g_assert_true (ev_view_has_selection (view));
		g_assert_true (ev_view_add_text_markup_annotation_for_selected_text_of_type (
			view, types[i]));
		g_assert_false (ev_view_has_selection (view));
	}
	g_assert_cmpint (added, ==, 3);

	output_uri = g_filename_to_uri (output_path, NULL, &error);
	g_assert_no_error (error);
	g_assert_true (ev_document_save (document, output_uri, &error));
	g_assert_no_error (error);

	gtk_window_destroy (GTK_WINDOW (window));
	while (g_main_context_iteration (NULL, FALSE))
		;
	g_object_unref (model);
	g_clear_object (&document);
	reloaded = ev_document_factory_get_document_full (output_uri,
	                                                  EV_DOCUMENT_LOAD_FLAG_NO_CACHE,
	                                                  &error);
	g_assert_no_error (error);
	g_assert_nonnull (reloaded);
	reloaded_page = ev_document_get_page (reloaded, 0);
	annotations = ev_document_annotations_get_annotations (
		EV_DOCUMENT_ANNOTATIONS (reloaded), reloaded_page);
	g_assert_nonnull (annotations);

	for (GList *l = ev_mapping_list_get_list (annotations); l; l = l->next) {
		EvMapping *mapping = l->data;
		EvAnnotation *annotation = mapping->data;
		GdkRGBA saved_color;
		guint type_index;

		if (!EV_IS_ANNOTATION_TEXT_MARKUP (annotation))
			continue;
		switch (ev_annotation_text_markup_get_markup_type (
			EV_ANNOTATION_TEXT_MARKUP (annotation))) {
		case EV_ANNOTATION_TEXT_MARKUP_HIGHLIGHT:
			type_index = 0;
			break;
		case EV_ANNOTATION_TEXT_MARKUP_UNDERLINE:
			type_index = 1;
			break;
		case EV_ANNOTATION_TEXT_MARKUP_STRIKE_OUT:
			type_index = 2;
			break;
		default:
			continue;
		}

		found[type_index]++;
		ev_annotation_get_rgba (annotation, &saved_color);
		g_assert_cmpfloat_with_epsilon (saved_color.red, colors[type_index].red, 0.001);
		g_assert_cmpfloat_with_epsilon (saved_color.green, colors[type_index].green, 0.001);
		g_assert_cmpfloat_with_epsilon (saved_color.blue, colors[type_index].blue, 0.001);
		g_assert_cmpfloat_with_epsilon (saved_color.alpha, colors[type_index].alpha, 0.001);
	}
	for (guint i = 0; i < G_N_ELEMENTS (types); i++)
		g_assert_cmpint (found[i], ==, 1);

	ev_mapping_list_unref (annotations);
	g_clear_object (&reloaded_page);
	g_clear_object (&reloaded);
	ev_shutdown ();
	g_assert_cmpint (g_remove (input_path), ==, 0);
	g_assert_cmpint (g_remove (output_path), ==, 0);
	g_assert_cmpint (g_rmdir (tmp_dir), ==, 0);
	return 0;
}
