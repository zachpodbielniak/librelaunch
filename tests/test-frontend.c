/* test-frontend.c - LaunchFrontend contract and the selection rule
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#include "launch-test-util.h"

/* -- a configurable fake frontend ----------------------------------------- */

#define TEST_TYPE_FRONTEND (test_frontend_get_type ())
G_DECLARE_FINAL_TYPE(TestFrontend, test_frontend, TEST, FRONTEND, LaunchFrontend)

struct _TestFrontend
{
	LaunchFrontend  parent_instance;
	gchar          *name;
	gboolean        available;
	gboolean        explicit_only;
	gint            runs;
};

G_DEFINE_FINAL_TYPE(TestFrontend, test_frontend, LAUNCH_TYPE_FRONTEND)

static const gchar * const gtk_aliases[] = { "gtk4", NULL };
static const gchar * const no_aliases[] = { NULL };

static const gchar *
test_frontend_get_name(
	LaunchFrontend *frontend
){
	return TEST_FRONTEND(frontend)->name;
}

static const gchar * const *
test_frontend_get_aliases(
	LaunchFrontend *frontend
){
	return g_strcmp0(TEST_FRONTEND(frontend)->name, "gtk") == 0 ? gtk_aliases : no_aliases;
}

static gboolean
test_frontend_is_available(
	LaunchFrontend  *frontend,
	GError         **error
){
	if (TEST_FRONTEND(frontend)->available)
		return TRUE;
	g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NOT_SUPPORTED, "no display");
	return FALSE;
}

static gboolean
test_frontend_get_explicit_only(
	LaunchFrontend *frontend
){
	return TEST_FRONTEND(frontend)->explicit_only;
}

static gboolean
test_frontend_handles_verb(
	LaunchFrontend *frontend,
	const gchar    *verb
){
	return g_strcmp0(TEST_FRONTEND(frontend)->name, "cli") == 0 && g_strcmp0(verb, "list") == 0;
}

static gint
test_frontend_run(
	LaunchFrontend  *frontend,
	LaunchApp       *app,
	gint             argc,
	gchar          **argv
){
	(void)app;
	(void)argc;
	(void)argv;
	TEST_FRONTEND(frontend)->runs++;
	return 42;
}

static void
test_frontend_finalize(
	GObject *object
){
	g_free(TEST_FRONTEND(object)->name);
	G_OBJECT_CLASS(test_frontend_parent_class)->finalize(object);
}

static void
test_frontend_class_init(
	TestFrontendClass *klass
){
	LaunchFrontendClass *frontend_class;

	frontend_class = LAUNCH_FRONTEND_CLASS(klass);
	G_OBJECT_CLASS(klass)->finalize = test_frontend_finalize;
	frontend_class->get_name = test_frontend_get_name;
	frontend_class->get_aliases = test_frontend_get_aliases;
	frontend_class->is_available = test_frontend_is_available;
	frontend_class->get_explicit_only = test_frontend_get_explicit_only;
	frontend_class->handles_verb = test_frontend_handles_verb;
	frontend_class->run = test_frontend_run;
}

static void
test_frontend_init(
	TestFrontend *self
){
	self->available = TRUE;
}

static TestFrontend *
make_frontend(
	const gchar *name,
	gboolean     available,
	gboolean     explicit_only
){
	TestFrontend *frontend;

	frontend = g_object_new(TEST_TYPE_FRONTEND, NULL);
	frontend->name = g_strdup(name);
	frontend->available = available;
	frontend->explicit_only = explicit_only;
	return frontend;
}

/* -- a frontend that implements nothing optional --------------------------- */

#define TEST_TYPE_BARE (test_bare_get_type ())
G_DECLARE_FINAL_TYPE(TestBare, test_bare, TEST, BARE, LaunchFrontend)
struct _TestBare { LaunchFrontend parent_instance; };
G_DEFINE_FINAL_TYPE(TestBare, test_bare, LAUNCH_TYPE_FRONTEND)

static const gchar *
test_bare_get_name(
	LaunchFrontend *frontend
){
	(void)frontend;
	return "bare";
}

static void
test_bare_class_init(
	TestBareClass *klass
){
	LAUNCH_FRONTEND_CLASS(klass)->get_name = test_bare_get_name;
}

static void
test_bare_init(
	TestBare *self
){
	(void)self;
}

/* -- tests ------------------------------------------------------------------ */

/* optional vfuncs have documented defaults; a missing run() fails */
static void
test_defaults(
	void
){
	g_autoptr(TestBare) bare = NULL;
	g_autoptr(LaunchApp) app = NULL;

	bare = g_object_new(TEST_TYPE_BARE, NULL);
	app = launch_app_new(NULL);
	g_assert_cmpstr(launch_frontend_get_description(LAUNCH_FRONTEND(bare)), ==, "");
	g_assert_null(launch_frontend_get_aliases(LAUNCH_FRONTEND(bare))[0]);
	g_assert_true(launch_frontend_is_available(LAUNCH_FRONTEND(bare), NULL));
	g_assert_false(launch_frontend_get_explicit_only(LAUNCH_FRONTEND(bare)));
	g_assert_false(launch_frontend_handles_verb(LAUNCH_FRONTEND(bare), "list"));

	if (g_test_subprocess())
	{
		/* G_DEBUG=fatal-criticals is not set in the subprocess */
		g_assert_cmpint(launch_frontend_run(LAUNCH_FRONTEND(bare), app, 0, NULL), ==, 1);
		return;
	}
	g_test_trap_subprocess(NULL, 0, G_TEST_SUBPROCESS_DEFAULT);
	g_test_trap_assert_stderr("*does not implement run()*");
}

/* names and aliases are unique, matching is case-insensitive */
static void
test_register_and_lookup(
	void
){
	g_autoptr(LaunchFrontendRegistry) registry = NULL;
	g_autoptr(TestFrontend) gtk = NULL;
	g_autoptr(TestFrontend) clash = NULL;
	g_autoptr(GError) error = NULL;

	registry = launch_frontend_registry_new();
	gtk = make_frontend("gtk", TRUE, FALSE);
	g_assert_true(launch_frontend_registry_register(registry, LAUNCH_FRONTEND(gtk), &error));
	g_assert_no_error(error);
	g_assert_true(launch_frontend_registry_lookup(registry, "GTK4") == LAUNCH_FRONTEND(gtk));
	g_assert_null(launch_frontend_registry_lookup(registry, "tui"));
	g_assert_null(launch_frontend_registry_lookup(registry, NULL));

	/* a second frontend may not claim an existing alias as its name */
	clash = make_frontend("gtk4", TRUE, FALSE);
	g_assert_false(launch_frontend_registry_register(registry, LAUNCH_FRONTEND(clash), &error));
	g_assert_error(error, LAUNCH_ERROR, LAUNCH_ERROR_CONFLICT);
	g_assert_cmpuint(g_list_model_get_n_items(launch_frontend_registry_list(registry)), ==, 1);
}

/* the selection rule: explicit, env/config/default, fallback, verbs */
static void
test_select(
	void
){
	g_autoptr(LaunchFrontendRegistry) registry = NULL;
	g_autoptr(TestFrontend) gtk = NULL;
	g_autoptr(TestFrontend) cli = NULL;
	g_autoptr(TestFrontend) daemon = NULL;
	g_autoptr(GError) error = NULL;
	g_autofree gchar *notice = NULL;
	LaunchFrontend *chosen;

	g_unsetenv("LAUNCH_FRONTEND");
	registry = launch_frontend_registry_new();
	daemon = make_frontend("daemon", TRUE, TRUE);
	gtk = make_frontend("gtk", FALSE, FALSE);
	cli = make_frontend("cli", TRUE, FALSE);
	/* the daemon first: explicit-only frontends are never a fallback */
	g_assert_true(launch_frontend_registry_register(registry, LAUNCH_FRONTEND(daemon), NULL));
	g_assert_true(launch_frontend_registry_register(registry, LAUNCH_FRONTEND(gtk), NULL));
	g_assert_true(launch_frontend_registry_register(registry, LAUNCH_FRONTEND(cli), NULL));

	/* the default (gtk) has no display: fall back to cli with a notice */
	chosen = launch_frontend_registry_select(registry, NULL, NULL, &notice, &error);
	g_assert_no_error(error);
	g_assert_true(chosen == LAUNCH_FRONTEND(cli));
	g_assert_nonnull(notice);
	g_assert_nonnull(strstr(notice, "no display"));
	g_clear_pointer(&notice, g_free);

	/* an explicit unavailable choice is an error, never a fallback */
	chosen = launch_frontend_registry_select(registry, "gtk", NULL, &notice, &error);
	g_assert_null(chosen);
	g_assert_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NOT_SUPPORTED);
	g_clear_error(&error);
	chosen = launch_frontend_registry_select(registry, "nope", NULL, NULL, &error);
	g_assert_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NOT_FOUND);
	g_clear_error(&error);

	/* the configured name, overridden by the environment */
	chosen = launch_frontend_registry_select(registry, NULL, "daemon", &notice, &error);
	g_assert_true(chosen == LAUNCH_FRONTEND(daemon));
	g_assert_null(notice);
	g_setenv("LAUNCH_FRONTEND", "cli", TRUE);
	chosen = launch_frontend_registry_select(registry, NULL, "daemon", NULL, &error);
	g_assert_true(chosen == LAUNCH_FRONTEND(cli));
	g_unsetenv("LAUNCH_FRONTEND");

	/* verbs */
	g_assert_true(launch_frontend_registry_lookup_verb(registry, "list") == LAUNCH_FRONTEND(cli));
	g_assert_null(launch_frontend_registry_lookup_verb(registry, "--help"));
	g_assert_null(launch_frontend_registry_lookup_verb(registry, "frobnicate"));

	/* run reaches the subclass */
	{
		g_autoptr(LaunchApp) app = NULL;

		app = launch_app_new(NULL);
		g_assert_cmpint(launch_frontend_run(LAUNCH_FRONTEND(cli), app, 0, NULL), ==, 42);
		g_assert_cmpint(cli->runs, ==, 1);
	}
}

gint
main(
	gint    argc,
	gchar **argv
){
	g_test_init(&argc, &argv, NULL);
	g_test_add_func("/frontend/defaults", test_defaults);
	g_test_add_func("/frontend/register", test_register_and_lookup);
	g_test_add_func("/frontend/select", test_select);
	return g_test_run();
}
