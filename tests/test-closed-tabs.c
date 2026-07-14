#include <glib.h>

#include "ev-closed-tabs.h"

static void
test_closed_tabs_lifo (void)
{
	EvClosedTabs *tabs = ev_closed_tabs_new (10);
	g_autoptr(EvClosedTab) tab = NULL;

	g_assert_true (ev_closed_tabs_is_empty (tabs));
	ev_closed_tabs_push (tabs, "file:///tmp/first.pdf",
	                     EV_CLOSED_TAB_PRIMARY_PANE);
	ev_closed_tabs_push (tabs, "file:///tmp/second.pdf",
	                     EV_CLOSED_TAB_SECONDARY_PANE);

	tab = ev_closed_tabs_pop (tabs);
	g_assert_cmpstr (ev_closed_tab_get_uri (tab), ==,
	                 "file:///tmp/second.pdf");
	g_assert_cmpint (ev_closed_tab_get_pane (tab), ==,
	                 EV_CLOSED_TAB_SECONDARY_PANE);
	g_clear_pointer (&tab, ev_closed_tab_free);

	tab = ev_closed_tabs_pop (tabs);
	g_assert_cmpstr (ev_closed_tab_get_uri (tab), ==,
	                 "file:///tmp/first.pdf");
	g_assert_cmpint (ev_closed_tab_get_pane (tab), ==,
	                 EV_CLOSED_TAB_PRIMARY_PANE);
	g_clear_pointer (&tab, ev_closed_tab_free);
	g_assert_true (ev_closed_tabs_is_empty (tabs));

	ev_closed_tabs_free (tabs);
}

static void
test_closed_tabs_limit (void)
{
	EvClosedTabs *tabs = ev_closed_tabs_new (2);
	g_autoptr(EvClosedTab) tab = NULL;

	ev_closed_tabs_push (tabs, "file:///tmp/first.pdf",
	                     EV_CLOSED_TAB_PRIMARY_PANE);
	ev_closed_tabs_push (tabs, "file:///tmp/second.pdf",
	                     EV_CLOSED_TAB_PRIMARY_PANE);
	ev_closed_tabs_push (tabs, "file:///tmp/third.pdf",
	                     EV_CLOSED_TAB_PRIMARY_PANE);

	tab = ev_closed_tabs_pop (tabs);
	g_assert_cmpstr (ev_closed_tab_get_uri (tab), ==,
	                 "file:///tmp/third.pdf");
	g_clear_pointer (&tab, ev_closed_tab_free);
	tab = ev_closed_tabs_pop (tabs);
	g_assert_cmpstr (ev_closed_tab_get_uri (tab), ==,
	                 "file:///tmp/second.pdf");
	g_clear_pointer (&tab, ev_closed_tab_free);
	g_assert_true (ev_closed_tabs_is_empty (tabs));

	ev_closed_tabs_free (tabs);
}

int
main (int argc, char **argv)
{
	g_test_init (&argc, &argv, NULL);
	g_test_add_func ("/tabs/closed/lifo", test_closed_tabs_lifo);
	g_test_add_func ("/tabs/closed/limit", test_closed_tabs_limit);

	return g_test_run ();
}
