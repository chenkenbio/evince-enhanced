#include <glib.h>

#include "ev-file-helpers.h"

static void
test_local_uri_policy (void)
{
	g_assert_true (ev_file_is_local_uri ("file:///tmp/document.pdf"));

	g_assert_false (ev_file_is_local_uri (NULL));
	g_assert_false (ev_file_is_local_uri (""));
	g_assert_false (ev_file_is_local_uri ("/tmp/document.pdf"));
	g_assert_false (ev_file_is_local_uri ("file://localhost/tmp/document.pdf"));
	g_assert_false (ev_file_is_local_uri ("file://example.com/document.pdf"));
	g_assert_false (ev_file_is_local_uri ("file:////server/share/document.pdf"));
	g_assert_false (ev_file_is_local_uri ("http://example.com/document.pdf"));
	g_assert_false (ev_file_is_local_uri ("https://example.com/document.pdf"));
	g_assert_false (ev_file_is_local_uri ("ftp://example.com/document.pdf"));
	g_assert_false (ev_file_is_local_uri ("sftp://example.com/document.pdf"));
	g_assert_false (ev_file_is_local_uri ("smb://example.com/document.pdf"));
	g_assert_false (ev_file_is_local_uri ("dav://example.com/document.pdf"));
	g_assert_false (ev_file_is_local_uri ("recent:///document.pdf"));
	g_assert_false (ev_file_is_local_uri ("trash:///document.pdf"));
}

static void
test_remote_io_rejected (void)
{
	g_autoptr(GError) error = NULL;
	g_autofree char *mime_type = NULL;

	g_assert_false (ev_xfer_uri_simple (
		"https://example.com/document.pdf", "file:///tmp/document.pdf",
		&error));
	g_assert_error (error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED);
	g_clear_error (&error);

	g_assert_false (ev_file_copy_metadata (
		"file:///tmp/document.pdf", "sftp://example.com/document.pdf",
		&error));
	g_assert_error (error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED);
	g_clear_error (&error);

	mime_type = ev_file_get_mime_type (
		"https://example.com/document.pdf", TRUE, &error);
	g_assert_null (mime_type);
	g_assert_error (error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED);
}

static void
test_local_commandline_path (void)
{
	g_autoptr(GFile) file = NULL;
	g_autofree char *uri = NULL;

	file = g_file_new_for_commandline_arg ("/tmp/document.pdf");
	uri = g_file_get_uri (file);
	g_assert_true (ev_file_is_local_uri (uri));

	/* Check an authority before constructing a GFile: GLib may normalize this
	 * remote-host form into a local-looking file URI on Unix. */
	g_assert_false (
		ev_file_is_local_uri ("file://example.com/document.pdf"));
}

int
main (int argc, char **argv)
{
	g_test_init (&argc, &argv, NULL);
	g_test_add_func ("/network/local-uri-policy", test_local_uri_policy);
	g_test_add_func ("/network/remote-io-rejected", test_remote_io_rejected);
	g_test_add_func ("/network/local-commandline-path",
	                 test_local_commandline_path);

	return g_test_run ();
}
