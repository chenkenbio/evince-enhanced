#include <cairo-pdf.h>
#include <evince-document.h>
#include <glib.h>
#include <glib/gstdio.h>
#include <math.h>

static void
create_pdf (const char *path)
{
	cairo_surface_t *surface = cairo_pdf_surface_create (path, 612, 792);
	cairo_t *cr = cairo_create (surface);

	cairo_select_font_face (cr, "Sans", CAIRO_FONT_SLANT_NORMAL,
	                        CAIRO_FONT_WEIGHT_NORMAL);
	cairo_set_font_size (cr, 20);
	for (int i = 0; i < 3; i++) {
		cairo_move_to (cr, 72, 100 + i * 60);
		cairo_show_text (cr, i == 0 ? "highlight annotation text" :
		                     i == 1 ? "underline annotation text" :
		                              "strikeout annotation text");
	}
	cairo_move_to (cr, 0, 280);
	cairo_show_text (cr, "edge underline text");
	cairo_show_page (cr);
	cairo_destroy (cr);
	cairo_surface_destroy (surface);
}

static guint
count_nonwhite_pixels (cairo_surface_t   *surface,
		       const EvRectangle *area)
{
	unsigned char *data;
	int width;
	int height;
	int stride;
	guint count = 0;

	g_assert_cmpint (cairo_surface_get_type (surface), ==, CAIRO_SURFACE_TYPE_IMAGE);
	cairo_surface_flush (surface);
	data = cairo_image_surface_get_data (surface);
	width = cairo_image_surface_get_width (surface);
	height = cairo_image_surface_get_height (surface);
	stride = cairo_image_surface_get_stride (surface);

	for (int y = MAX (0, (int) floor (area->y1));
	     y < MIN (height, (int) ceil (area->y2)); y++) {
		guint32 *row = (guint32 *) (data + y * stride);

		for (int x = MAX (0, (int) floor (area->x1));
		     x < MIN (width, (int) ceil (area->x2)); x++) {
			if ((row[x] & 0x00ffffff) != 0x00ffffff)
				count++;
		}
	}

	return count;
}

static EvAnnotation *
new_markup (EvPage                     *page,
	    EvAnnotationTextMarkupType  type)
{
	switch (type) {
	case EV_ANNOTATION_TEXT_MARKUP_HIGHLIGHT:
		return ev_annotation_text_markup_highlight_new (page);
	case EV_ANNOTATION_TEXT_MARKUP_UNDERLINE:
		return ev_annotation_text_markup_underline_new (page);
	case EV_ANNOTATION_TEXT_MARKUP_STRIKE_OUT:
		return ev_annotation_text_markup_strike_out_new (page);
	default:
		g_assert_not_reached ();
	}
}

static void
add_markup (EvDocument                 *document,
	    EvPage                     *page,
	    EvAnnotationTextMarkupType  type,
	    double                      x,
	    double                      y)
{
	EvAnnotation *annotation = new_markup (page, type);
	EvRectangle area = { x, y - 25, 360, y + 8 };

	ev_annotation_set_area (annotation, &area);
	ev_document_annotations_add_annotation (EV_DOCUMENT_ANNOTATIONS (document),
	                                        annotation, &area);
	/* SAVE_ALL exercises type replacement followed by area persistence. */
	ev_document_annotations_save_annotation (EV_DOCUMENT_ANNOTATIONS (document),
	                                         annotation,
	                                         EV_ANNOTATIONS_SAVE_ALL);
	/* add_annotation transfers this reference to the document's mapping list. */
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
	g_autoptr(EvPage) page = NULL;
	g_autoptr(EvPage) reloaded_page = NULL;
	EvAnnotation *note;
	EvAnnotation *inline_text;
	EvRectangle note_area = { 420, 80, 450, 110 };
	EvRectangle inline_text_area = { 72, 340, 430, 400 };
	const GdkRGBA inline_text_color = { 0.12, 0.35, 0.70, 1. };
	EvMappingList *annotations;
	int notes = 0;
	int inline_texts = 0;
	int highlights = 0;
	int underlines = 0;
	int strikeouts = 0;
	int edge_underlines = 0;

	tmp_dir = g_dir_make_tmp ("evince-annotation-test-XXXXXX", &error);
	g_assert_no_error (error);
	input_path = g_build_filename (tmp_dir, "input.pdf", NULL);
	output_path = g_build_filename (tmp_dir, "output.pdf", NULL);
	create_pdf (input_path);
	g_assert_true (ev_init ());

	input_uri = g_filename_to_uri (input_path, NULL, &error);
	g_assert_no_error (error);
	document = ev_document_factory_get_document (input_uri, &error);
	g_assert_no_error (error);
	g_assert_nonnull (document);
	g_assert_true (EV_IS_DOCUMENT_ANNOTATIONS (document));
	g_assert_true (ev_document_annotations_can_add_annotation (
		EV_DOCUMENT_ANNOTATIONS (document)));

	page = ev_document_get_page (document, 0);
	add_markup (document, page, EV_ANNOTATION_TEXT_MARKUP_HIGHLIGHT, 65, 100);
	add_markup (document, page, EV_ANNOTATION_TEXT_MARKUP_UNDERLINE, 65, 160);
	add_markup (document, page, EV_ANNOTATION_TEXT_MARKUP_STRIKE_OUT, 65, 220);
	add_markup (document, page, EV_ANNOTATION_TEXT_MARKUP_UNDERLINE, 0, 280);

	note = ev_annotation_text_new (page);
	ev_annotation_set_area (note, &note_area);
	ev_annotation_set_contents (note, "persistent text note");
	ev_document_annotations_add_annotation (EV_DOCUMENT_ANNOTATIONS (document),
	                                        note, &note_area);
	ev_document_annotations_save_annotation (EV_DOCUMENT_ANNOTATIONS (document),
	                                         note,
	                                         EV_ANNOTATIONS_SAVE_CONTENTS);
	/* add_annotation transfers this reference to the document's mapping list. */

	inline_text = ev_annotation_free_text_new (page);
	ev_annotation_set_area (inline_text, &inline_text_area);
	ev_annotation_set_contents (inline_text, "Draft inline text");
	ev_annotation_set_rgba (inline_text, &(GdkRGBA) { 0., 0., 0., 1. });
	ev_annotation_free_text_set_font_family (EV_ANNOTATION_FREE_TEXT (inline_text),
	                                        "Sans");
	ev_annotation_free_text_set_font_size (EV_ANNOTATION_FREE_TEXT (inline_text), 12.);
	ev_document_annotations_add_annotation (EV_DOCUMENT_ANNOTATIONS (document),
	                                        inline_text, &inline_text_area);

	/* Exercise post-creation edits as used by the editor and Properties dialog. */
	ev_annotation_set_contents (inline_text, "Inline café Καλημέρα");
	ev_annotation_set_rgba (inline_text, &inline_text_color);
	ev_annotation_free_text_set_font_family (EV_ANNOTATION_FREE_TEXT (inline_text),
	                                        "DejaVu Sans");
	ev_annotation_free_text_set_font_size (EV_ANNOTATION_FREE_TEXT (inline_text), 17.);
	ev_document_annotations_save_annotation (EV_DOCUMENT_ANNOTATIONS (document),
	                                         inline_text,
	                                         EV_ANNOTATIONS_SAVE_ALL);

	/* Rendering materializes Poppler's regenerated appearance stream and proves
	 * the annotation is direct page content rather than a sticky-note icon. */
	{
		EvRenderContext *rc = ev_render_context_new (page, 0, 1.);
		cairo_surface_t *surface = ev_document_render (document, rc);
		guint pixels;

		g_assert_nonnull (surface);
		pixels = count_nonwhite_pixels (surface, &inline_text_area);
		g_assert_cmpuint (pixels, >, 20);
		g_assert_cmpuint (pixels, <, 5000);
		cairo_surface_destroy (surface);
		g_object_unref (rc);
	}

	output_uri = g_filename_to_uri (output_path, NULL, &error);
	g_assert_no_error (error);
	g_assert_true (ev_document_save (document, output_uri, &error));
	g_assert_no_error (error);

	g_clear_object (&page);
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

		switch (ev_annotation_get_annotation_type (annotation)) {
		case EV_ANNOTATION_TYPE_TEXT:
			notes++;
			g_assert_cmpstr (ev_annotation_get_contents (annotation), ==,
			                 "persistent text note");
			break;
		case EV_ANNOTATION_TYPE_FREE_TEXT:
			{
				EvRectangle area;
				GdkRGBA color;

				inline_texts++;
				g_assert_cmpstr (ev_annotation_get_contents (annotation), ==,
				                 "Inline café Καλημέρα");
				g_assert_cmpstr (ev_annotation_free_text_get_font_family (
					EV_ANNOTATION_FREE_TEXT (annotation)), ==, "DejaVu Sans");
				g_assert_cmpfloat_with_epsilon (
					ev_annotation_free_text_get_font_size (
						EV_ANNOTATION_FREE_TEXT (annotation)), 17., 0.01);
				ev_annotation_get_rgba (annotation, &color);
				g_assert_cmpfloat_with_epsilon (color.red, inline_text_color.red, 0.001);
				g_assert_cmpfloat_with_epsilon (color.green, inline_text_color.green, 0.001);
				g_assert_cmpfloat_with_epsilon (color.blue, inline_text_color.blue, 0.001);
				ev_annotation_get_area (annotation, &area);
				g_assert_cmpfloat_with_epsilon (area.x1, inline_text_area.x1, 0.01);
				g_assert_cmpfloat_with_epsilon (area.y1, inline_text_area.y1, 0.01);
				g_assert_cmpfloat_with_epsilon (area.x2, inline_text_area.x2, 0.01);
				g_assert_cmpfloat_with_epsilon (area.y2, inline_text_area.y2, 0.01);
			}
			break;
		case EV_ANNOTATION_TYPE_TEXT_MARKUP:
			switch (ev_annotation_text_markup_get_markup_type (
				EV_ANNOTATION_TEXT_MARKUP (annotation))) {
			case EV_ANNOTATION_TEXT_MARKUP_HIGHLIGHT:
				highlights++;
				break;
			case EV_ANNOTATION_TEXT_MARKUP_UNDERLINE:
				{
					EvRectangle area;

					ev_annotation_get_area (annotation, &area);
					g_assert_cmpfloat (area.x2, >, area.x1);
					g_assert_cmpfloat (area.y2, >, area.y1);
					if (fabs (area.x1) < 0.01)
						edge_underlines++;
				}
				underlines++;
				break;
			case EV_ANNOTATION_TEXT_MARKUP_STRIKE_OUT:
				strikeouts++;
				break;
			default:
				break;
			}
			break;
		default:
			break;
		}
	}

	g_assert_cmpint (notes, ==, 1);
	g_assert_cmpint (inline_texts, ==, 1);
	g_assert_cmpint (highlights, ==, 1);
	g_assert_cmpint (underlines, ==, 2);
	g_assert_cmpint (strikeouts, ==, 1);
	g_assert_cmpint (edge_underlines, ==, 1);
	{
		EvRenderContext *rc = ev_render_context_new (reloaded_page, 0, 1.);
		cairo_surface_t *surface = ev_document_render (reloaded, rc);
		guint pixels;

		g_assert_nonnull (surface);
		pixels = count_nonwhite_pixels (surface, &inline_text_area);
		g_assert_cmpuint (pixels, >, 20);
		g_assert_cmpuint (pixels, <, 5000);
		cairo_surface_destroy (surface);
		g_object_unref (rc);
	}

	ev_mapping_list_unref (annotations);
	g_clear_object (&reloaded_page);
	g_clear_object (&reloaded);
	ev_shutdown ();
	g_assert_cmpint (g_remove (input_path), ==, 0);
	g_assert_cmpint (g_remove (output_path), ==, 0);
	g_assert_cmpint (g_rmdir (tmp_dir), ==, 0);
	return 0;
}
