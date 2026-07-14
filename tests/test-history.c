#include <cairo-pdf.h>
#include <evince-document.h>
#include <evince-view.h>
#include <glib.h>
#include <glib/gstdio.h>

#include "ev-history.h"

typedef struct {
	EvDocumentModel *model;
	int activations;
	EvLinkDestType type;
	int page;
	double left;
	double top;
	double zoom;
	gboolean exact;
} Capture;

static void
create_pdf (const char *path)
{
	cairo_surface_t *surface = cairo_pdf_surface_create (path, 612, 792);
	cairo_t *cr = cairo_create (surface);

	for (int page = 0; page < 5; page++) {
		cairo_move_to (cr, 72, 100);
		cairo_show_text (cr, "history test page");
		cairo_show_page (cr);
	}
	cairo_destroy (cr);
	cairo_surface_destroy (surface);
}

static EvLink *
new_xyz_link (const char *title,
	      int         page,
	      double      left,
	      double      top,
	      double      zoom,
	      gboolean    exact)
{
	EvLinkDest *dest = ev_link_dest_new_xyz (page, left, top, zoom,
	                                        TRUE, TRUE, TRUE);
	EvLinkAction *action = ev_link_action_new_dest (dest);
	EvLink *link = ev_link_new (title, action);

	if (exact)
		g_object_set_data (G_OBJECT (link), "evince-exact-history-view",
		                   GINT_TO_POINTER (TRUE));
	g_object_unref (action);
	g_object_unref (dest);
	return link;
}

static void
activate_link_cb (EvHistory *history,
	          EvLink    *link,
	          Capture   *capture)
{
	EvLinkAction *action = ev_link_get_action (link);
	EvLinkDest *dest = ev_link_action_get_dest (action);
	gboolean change;

	capture->activations++;
	capture->type = ev_link_dest_get_dest_type (dest);
	capture->page = ev_link_dest_get_page (dest);
	capture->left = ev_link_dest_get_left (dest, &change);
	capture->top = ev_link_dest_get_top (dest, &change);
	capture->zoom = ev_link_dest_get_zoom (dest, &change);
	capture->exact = GPOINTER_TO_INT (g_object_get_data (
		G_OBJECT (link), "evince-exact-history-view"));

	ev_document_model_set_page (capture->model, capture->page);
	if (capture->type == EV_LINK_DEST_TYPE_XYZ)
		ev_document_model_set_scale (capture->model, capture->zoom);
}

static void
test_link_round_trip (EvDocument *document)
{
	EvDocumentModel *model = ev_document_model_new ();
	EvHistory *history = ev_history_new (model);
	EvLink *backlink = new_xyz_link ("Backlink", 0, 37.5, 92.25, 0.75, TRUE);
	EvLink *target = new_xyz_link ("Target", 3, 12, 44, 1.5, FALSE);
	Capture capture = { .model = model };
	GList *back_list;

	g_signal_connect (history, "activate-link", G_CALLBACK (activate_link_cb),
	                  &capture);
	ev_document_model_set_document (model, document);
	ev_document_model_set_page (model, 0);
	ev_document_model_set_scale (model, 0.75);

	ev_history_add_link (history, backlink);
	ev_history_add_link (history, target);
	ev_document_model_set_page (model, 3);
	ev_document_model_set_scale (model, 1.5);

	back_list = ev_history_get_back_list (history);
	g_assert_cmpuint (g_list_length (back_list), ==, 2);
	g_list_free (back_list);
	g_assert_true (ev_history_can_go_back (history));

	ev_history_go_back (history);
	g_assert_cmpint (capture.activations, ==, 1);
	g_assert_cmpint (capture.type, ==, EV_LINK_DEST_TYPE_XYZ);
	g_assert_cmpint (capture.page, ==, 0);
	g_assert_cmpfloat_with_epsilon (capture.left, 37.5, 0.0001);
	g_assert_cmpfloat_with_epsilon (capture.top, 92.25, 0.0001);
	g_assert_cmpfloat_with_epsilon (capture.zoom, 0.75, 0.0001);
	g_assert_true (capture.exact);
	g_assert_true (ev_history_can_go_forward (history));

	ev_history_go_forward (history);
	g_assert_cmpint (capture.activations, ==, 2);
	g_assert_cmpint (capture.page, ==, 3);
	g_assert_cmpfloat_with_epsilon (capture.zoom, 1.5, 0.0001);
	g_assert_false (capture.exact);

	g_object_unref (target);
	g_object_unref (backlink);
	g_object_unref (history);
	g_object_unref (model);
}

static void
test_first_stop_page_jump (EvDocument *document)
{
	EvDocumentModel *model = ev_document_model_new ();
	EvHistory *history = ev_history_new (model);
	Capture capture = { .model = model };

	g_signal_connect (history, "activate-link", G_CALLBACK (activate_link_cb),
	                  &capture);
	ev_document_model_set_document (model, document);
	ev_document_model_set_page (model, 0);
	ev_document_model_set_page (model, 4);

	g_assert_true (ev_history_can_go_back (history));
	ev_history_go_back (history);
	g_assert_cmpint (capture.activations, ==, 1);
	g_assert_cmpint (capture.page, ==, 0);
	g_assert_true (ev_history_can_go_forward (history));
	ev_history_go_forward (history);
	g_assert_cmpint (capture.page, ==, 4);

	g_object_unref (history);
	g_object_unref (model);
}

static void
test_drift_visits_recorded_stop (EvDocument *document)
{
	EvDocumentModel *model = ev_document_model_new ();
	EvHistory *history = ev_history_new (model);
	Capture capture = { .model = model };

	g_signal_connect (history, "activate-link", G_CALLBACK (activate_link_cb),
	                  &capture);
	ev_document_model_set_document (model, document);
	ev_document_model_set_page (model, 0);
	ev_history_add_page (history, 2);
	ev_document_model_set_page (model, 2);

	/* Simulate ordinary page navigation away from an existing stop. Back must
	 * visit page 2 before walking to its page-0 predecessor. */
	ev_document_model_set_page (model, 4);
	g_assert_true (ev_history_can_go_back (history));
	ev_history_go_back (history);
	g_assert_cmpint (capture.page, ==, 2);
	ev_history_go_back (history);
	g_assert_cmpint (capture.page, ==, 0);

	g_object_unref (history);
	g_object_unref (model);
}

int
main (int argc, char **argv)
{
	g_autofree char *tmp_dir = NULL;
	g_autofree char *pdf_path = NULL;
	g_autofree char *uri = NULL;
	g_autoptr(GError) error = NULL;
	g_autoptr(EvDocument) document = NULL;

	tmp_dir = g_dir_make_tmp ("evince-history-test-XXXXXX", &error);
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

	test_link_round_trip (document);
	test_first_stop_page_jump (document);
	test_drift_visits_recorded_stop (document);
	g_clear_object (&document);
	ev_shutdown ();
	g_assert_cmpint (g_remove (pdf_path), ==, 0);
	g_assert_cmpint (g_rmdir (tmp_dir), ==, 0);
	return 0;
}
