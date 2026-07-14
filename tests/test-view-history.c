#include <cairo-pdf.h>
#include <evince-document.h>
#include <evince-view.h>
#include <glib/gstdio.h>
#include <gtk/gtk.h>
#include <math.h>

typedef struct {
	EvLink *link;
	EvLink *backlink;
	int emissions;
} LinkCapture;

static void
create_pdf (const char *path)
{
	cairo_surface_t *surface = cairo_pdf_surface_create (path, 612, 792);
	cairo_t *cr = cairo_create (surface);

	for (int page = 0; page < 5; page++) {
		cairo_move_to (cr, 72, 100);
		cairo_show_text (cr, "view history test page");
		cairo_show_page (cr);
	}
	cairo_destroy (cr);
	cairo_surface_destroy (surface);
}

static void
handle_link_cb (EvView      *view,
	        EvLink      *link,
	        EvLink      *backlink,
	        LinkCapture *capture)
{
	capture->emissions++;
	if (capture->emissions != 1)
		return;
	capture->link = g_object_ref (link);
	capture->backlink = g_object_ref (backlink);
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

int
main (int argc, char **argv)
{
	g_autofree char *tmp_dir = NULL;
	g_autofree char *pdf_path = NULL;
	g_autofree char *uri = NULL;
	g_autoptr(GError) error = NULL;
	g_autoptr(EvDocument) document = NULL;
	EvDocumentModel *model;
	EvView *view;
	GtkWidget *scroller;
	GtkWidget *window;
	EvLinkDest *target_dest;
	EvLinkAction *target_action;
	EvLink *target;
	EvLinkAction *backlink_action;
	EvLinkDest *backlink_dest;
	LinkCapture capture = { 0 };
	gboolean change_left, change_top, change_zoom;
	double left, top, zoom;

	if (!gtk_init_check ())
		return 77;

	tmp_dir = g_dir_make_tmp ("evince-view-history-test-XXXXXX", &error);
	g_assert_no_error (error);
	pdf_path = g_build_filename (tmp_dir, "history.pdf", NULL);
	create_pdf (pdf_path);
	g_assert_true (ev_init ());
	uri = g_filename_to_uri (pdf_path, NULL, &error);
	g_assert_no_error (error);
	document = ev_document_factory_get_document_full (uri,
	                                                  EV_DOCUMENT_LOAD_FLAG_NO_CACHE,
	                                                  &error);
	g_assert_no_error (error);
	g_assert_nonnull (document);

	model = ev_document_model_new_with_document (document);
	ev_document_model_set_sizing_mode (model, EV_SIZING_FREE);
	ev_document_model_set_scale (model, 0.75);
	ev_document_model_set_page (model, 0);
	view = ev_view_new ();
	ev_view_set_model (view, model);
	ev_view_set_allow_links_change_zoom (view, TRUE);
	g_signal_connect (view, "handle-link", G_CALLBACK (handle_link_cb), &capture);

	scroller = gtk_scrolled_window_new ();
	gtk_scrolled_window_set_child (GTK_SCROLLED_WINDOW (scroller), GTK_WIDGET (view));
	window = gtk_window_new ();
	gtk_window_set_default_size (GTK_WINDOW (window), 800, 600);
	gtk_window_set_child (GTK_WINDOW (window), scroller);
	gtk_window_present (GTK_WINDOW (window));
	iterate_until_allocated (GTK_WIDGET (view));

	/* Reassert a sub-100% zoom after allocation, then follow a PDF-style XYZ
	 * destination. The backlink must retain the complete prior view. */
	ev_document_model_set_sizing_mode (model, EV_SIZING_FREE);
	ev_document_model_set_scale (model, 0.75);
	ev_document_model_set_page (model, 0);
	target_dest = ev_link_dest_new_xyz (3, 10, 20, 1.5,
	                                    TRUE, TRUE, TRUE);
	target_action = ev_link_action_new_dest (target_dest);
	target = ev_link_new ("target", target_action);
	ev_view_handle_link (view, target);

	g_assert_cmpint (capture.emissions, ==, 1);
	g_assert_nonnull (capture.backlink);
	g_assert_true (GPOINTER_TO_INT (g_object_get_data (
		G_OBJECT (capture.backlink), "evince-exact-history-view")));
	backlink_action = ev_link_get_action (capture.backlink);
	backlink_dest = ev_link_action_get_dest (backlink_action);
	g_assert_cmpint (ev_link_dest_get_dest_type (backlink_dest), ==,
	                 EV_LINK_DEST_TYPE_XYZ);
	g_assert_cmpint (ev_link_dest_get_page (backlink_dest), ==, 0);
	left = ev_link_dest_get_left (backlink_dest, &change_left);
	top = ev_link_dest_get_top (backlink_dest, &change_top);
	zoom = ev_link_dest_get_zoom (backlink_dest, &change_zoom);
	g_assert_true (change_left);
	g_assert_true (change_top);
	g_assert_true (change_zoom);
	g_assert_cmpfloat_with_epsilon (zoom, 0.75, 0.0001);
	g_assert_true (isfinite (left));
	g_assert_true (isfinite (top));
	g_assert_cmpint (ev_document_model_get_page (model), ==, 3);
	g_assert_cmpfloat_with_epsilon (ev_document_model_get_scale (model),
	                                1.5, 0.0001);

	/* Following the captured backlink must restore even a zoom below 100%. */
	ev_view_handle_link (view, capture.backlink);
	g_assert_cmpint (ev_document_model_get_page (model), ==, 0);
	g_assert_cmpfloat_with_epsilon (ev_document_model_get_scale (model),
	                                0.75, 0.0001);

	g_object_unref (capture.backlink);
	g_object_unref (capture.link);
	g_object_unref (target);
	g_object_unref (target_action);
	g_object_unref (target_dest);
	gtk_window_destroy (GTK_WINDOW (window));
	while (g_main_context_iteration (NULL, FALSE))
		;
	g_object_unref (model);
	g_clear_object (&document);
	ev_shutdown ();
	g_assert_cmpint (g_remove (pdf_path), ==, 0);
	g_assert_cmpint (g_rmdir (tmp_dir), ==, 0);
	return 0;
}
