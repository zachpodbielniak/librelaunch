/* main.c - the `librelaunch` binary: option parsing and frontend dispatch
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * One binary, several frontends: `librelaunch` opens the GTK client,
 * `librelaunch list` (any CLI verb) runs the CLI, `librelaunch --daemon`
 * runs headless.  This file only parses the global options and hands the
 * remaining arguments to the chosen #LaunchFrontend; every decision lives
 * in librelaunch-1.0.
 */

#include <stdlib.h>
#include <locale.h>
#include <librelaunch.h>
#include "clients.h"

static const gchar license_text[] =
	"librelaunch - a library-first app and game launcher\n"
	"Copyright (C) 2026 Zach Podbielniak\n"
	"\n"
	"This program is free software: you can redistribute it and/or modify\n"
	"it under the terms of the GNU Affero General Public License as published\n"
	"by the Free Software Foundation, either version 3 of the License, or\n"
	"(at your option) any later version.\n"
	"\n"
	"This program is distributed in the hope that it will be useful,\n"
	"but WITHOUT ANY WARRANTY; without even the implied warranty of\n"
	"MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the\n"
	"GNU Affero General Public License for more details.\n"
	"\n"
	"You should have received a copy of the GNU Affero General Public License\n"
	"along with this program.  If not, see <https://www.gnu.org/licenses/>.\n";

static const gchar help_description[] =
	"Frontends:\n"
	"  (none)        the GTK client (falls back to the CLI without a display)\n"
	"  VERB ...      a CLI verb runs the CLI: list, search, show, launch, pick, ...\n"
	"  --daemon      headless service: owns the control socket and session tracking\n"
	"\n"
	"Examples:\n"
	"  librelaunch                         open the GTK client\n"
	"  librelaunch --picker                small quick-launch window\n"
	"  librelaunch list --format=fzf       one item per line for fzf\n"
	"  librelaunch pick                    choose with fzf and launch\n"
	"  librelaunch launch 'Half-Life 2' -p 'gamescope 1440p'\n"
	"  librelaunch query 'items | filter favorite | sort last_played DESC'\n"
	"  librelaunch --daemon                run headless (see librelaunchctl)\n"
	"  librelaunch --generate-yaml-config > ~/.config/librelaunch/config.yaml\n"
	"  librelaunch --generate-c-config > ~/.config/librelaunch/config.c\n"
	"  librelaunch --recompile             check that config.c compiles\n"
	"\n"
	"Configuration is read from $LAUNCH_CONFIG, --config, then\n"
	"$XDG_CONFIG_HOME/librelaunch/config.yaml and the system directories;\n"
	"with none present the built-in defaults are used.  An optional\n"
	"~/.config/librelaunch/config.c is compiled with crispy and applied last.\n"
	"\n"
	"librelaunchctl(1) controls a running instance; `librelaunchctl mcp` serves MCP.";

/* option storage, filled by GOptionContext */
static gchar    *opt_frontend = NULL;
static gboolean  opt_daemon = FALSE;
static gboolean  opt_picker = FALSE;
static gboolean  opt_list_frontends = FALSE;
static gboolean  opt_version = FALSE;
static gboolean  opt_license = FALSE;
static gchar    *opt_config = NULL;
static gchar    *opt_c_config = NULL;
static gboolean  opt_no_c_config = FALSE;
static gboolean  opt_recompile = FALSE;
static gboolean  opt_generate_yaml = FALSE;
static gboolean  opt_generate_c = FALSE;

static GOptionEntry entries[] = {
	{ "frontend", 'f', 0, G_OPTION_ARG_STRING, &opt_frontend,
	  "Frontend to run (gtk, cli, daemon)", "NAME" },
	{ "daemon", 'd', 0, G_OPTION_ARG_NONE, &opt_daemon,
	  "Run headless; same as --frontend=daemon", NULL },
	{ "picker", 0, 0, G_OPTION_ARG_NONE, &opt_picker,
	  "Open the small quick-launch window (GTK)", NULL },
	{ "list-frontends", 0, 0, G_OPTION_ARG_NONE, &opt_list_frontends,
	  "List the frontends built into this binary and exit", NULL },
	{ "version", 'V', 0, G_OPTION_ARG_NONE, &opt_version,
	  "Print version and build features and exit", NULL },
	{ "license", 0, 0, G_OPTION_ARG_NONE, &opt_license,
	  "Print the license (AGPL-3.0-or-later) and exit", NULL },
	{ "config", 'c', 0, G_OPTION_ARG_FILENAME, &opt_config,
	  "Use this YAML configuration file", "FILE" },
	{ "c-config", 0, 0, G_OPTION_ARG_FILENAME, &opt_c_config,
	  "Use this C configuration file (compiled with crispy)", "FILE" },
	{ "no-c-config", 0, 0, G_OPTION_ARG_NONE, &opt_no_c_config,
	  "Do not compile or apply a config.c", NULL },
	{ "recompile", 0, 0, G_OPTION_ARG_NONE, &opt_recompile,
	  "Recompile config.c even if cached, report the result and exit", NULL },
	{ "generate-yaml-config", 0, 0, G_OPTION_ARG_NONE, &opt_generate_yaml,
	  "Print the default YAML configuration and exit", NULL },
	{ "generate-c-config", 0, 0, G_OPTION_ARG_NONE, &opt_generate_c,
	  "Print the C configuration template and exit", NULL },
	{ NULL }
};

/*
 * register_builtin_frontends:
 *
 * Registers the frontends compiled into this binary, in fallback order:
 * GTK first (the default), then the CLI, then the explicit-only daemon
 * and terminal UI.
 */
static void
register_builtin_frontends(
	LaunchApp *app
){
	LaunchFrontendRegistry *registry;
	GPtrArray *frontends;
	guint i;

	registry = launch_app_get_frontends(app);
	frontends = g_ptr_array_new_with_free_func(g_object_unref);

#ifdef LAUNCH_HAVE_GTK_FRONTEND
	g_ptr_array_add(frontends, launch_gtk_frontend_new());
#endif
#ifdef LAUNCH_HAVE_CLI_FRONTEND
	g_ptr_array_add(frontends, launch_cli_frontend_new());
#endif
#ifdef LAUNCH_HAVE_DAEMON_FRONTEND
	g_ptr_array_add(frontends, launch_daemon_frontend_new());
#endif
#ifdef LAUNCH_HAVE_TUI_FRONTEND
	g_ptr_array_add(frontends, launch_tui_frontend_new());
#endif

	for (i = 0; i < frontends->len; i++)
	{
		g_autoptr(GError) error = NULL;

		if (!launch_frontend_registry_register(registry, g_ptr_array_index(frontends, i), &error))
			g_warning("%s", error->message);
	}
	g_ptr_array_unref(frontends);
}

/*
 * list_frontends:
 *
 * `--list-frontends`: name, availability here, and description.
 */
static gint
list_frontends(
	LaunchApp *app
){
	GListModel *model;
	guint i;
	guint n;

	model = launch_frontend_registry_list(launch_app_get_frontends(app));
	n = g_list_model_get_n_items(model);
	if (n == 0)
		g_print("no frontends are built into this binary\n");
	for (i = 0; i < n; i++)
	{
		g_autoptr(LaunchFrontend) frontend = NULL;
		g_autoptr(GError) error = NULL;
		gboolean available;

		frontend = g_list_model_get_item(model, i);
		available = launch_frontend_is_available(frontend, &error);
		g_print("%-8s %-14s %s\n", launch_frontend_get_name(frontend),
		        available ? "available" : "unavailable", launch_frontend_get_description(frontend));
	}
	return EXIT_SUCCESS;
}

/*
 * load_config:
 *
 * YAML (embedded defaults, then --config or the search path), then an
 * optional config.c.  Warnings go to stderr; only a missing --config file
 * or an unparsable YAML file is fatal.  A config.c that fails to compile
 * warns and the YAML result stays in effect.
 */
static LaunchConfig *
load_config(
	GError **error
){
	g_autoptr(LaunchConfig) config = NULL;
	g_autofree gchar *c_path = NULL;
	g_auto(GStrv) warnings = NULL;
	guint i;

	config = launch_config_load(opt_config, error);
	if (config == NULL)
		return NULL;

	if (!opt_no_c_config)
	{
		c_path = opt_c_config != NULL ? g_strdup(opt_c_config) : launch_config_find_c_path();
		if (c_path != NULL)
		{
			g_autoptr(GError) c_error = NULL;

			if (!launch_config_apply_c_file(config, c_path, FALSE, &c_error))
				g_printerr("librelaunch: config.c not applied: %s\n", c_error->message);
		}
	}

	warnings = launch_config_get_warnings(config);
	for (i = 0; warnings[i] != NULL; i++)
		g_printerr("librelaunch: config: %s\n", warnings[i]);
	return g_steal_pointer(&config);
}

/*
 * recompile_c_config:
 *
 * `--recompile`: force a fresh compile of config.c and report.
 */
static gint
recompile_c_config(
	void
){
	g_autofree gchar *path = NULL;
	g_autofree gchar *so_path = NULL;
	g_autoptr(GError) error = NULL;

	path = opt_c_config != NULL ? g_strdup(opt_c_config) : launch_config_find_c_path();
	if (path == NULL)
	{
		g_printerr("librelaunch: no config.c found (see --generate-c-config)\n");
		return EXIT_FAILURE;
	}
	so_path = launch_config_compile_c_file(path, TRUE, &error);
	if (so_path == NULL)
	{
		g_printerr("librelaunch: %s\n", error->message);
		return EXIT_FAILURE;
	}
	g_print("compiled %s -> %s\n", path, so_path);
	return EXIT_SUCCESS;
}

/*
 * print_version:
 *
 * `--version`: version, git commit and the optional features compiled in.
 */
static void
print_version(
	void
){
	g_autofree gchar *features = NULL;

	features = launch_get_features_string();
	g_print("librelaunch %s (%s)\n", launch_get_version_string(), launch_get_git_sha());
	g_print("features: %s\n", features);
}

gint
main(
	gint    argc,
	gchar **argv
){
	g_autoptr(GOptionContext) context = NULL;
	g_autoptr(LaunchApp) app = NULL;
	g_autoptr(LaunchConfig) config = NULL;
	g_autoptr(GError) error = NULL;
	g_autofree gchar *notice = NULL;
	LaunchFrontend *frontend;
	LaunchFrontendRegistry *registry;

	setlocale(LC_ALL, "");

	/*
	 * Parse the global options only.  strict-posix stops at the first
	 * non-option, so `librelaunch launch X -p Y` leaves the verb and its
	 * own options for the CLI frontend; unknown options pass through for
	 * the toolkit.
	 */
	context = g_option_context_new("[VERB [ARGS...]]");
	g_option_context_set_summary(context, "A library-first app and game launcher.");
	g_option_context_set_description(context, help_description);
	g_option_context_add_main_entries(context, entries, NULL);
	g_option_context_set_strict_posix(context, TRUE);
	g_option_context_set_ignore_unknown_options(context, TRUE);
	if (!g_option_context_parse(context, &argc, &argv, &error))
	{
		g_printerr("librelaunch: %s\n", error->message);
		return 2;
	}

	/* informational flags that need no application core */
	if (opt_license)
	{
		g_print("%s", license_text);
		return EXIT_SUCCESS;
	}
	if (opt_version)
	{
		print_version();
		return EXIT_SUCCESS;
	}

	if (opt_generate_yaml)
	{
		g_print("%s", launch_config_get_default_yaml());
		return EXIT_SUCCESS;
	}
	if (opt_generate_c)
	{
		g_print("%s", launch_config_get_default_c());
		return EXIT_SUCCESS;
	}
	if (opt_recompile)
		return recompile_c_config();

	config = load_config(&error);
	if (config == NULL)
	{
		g_printerr("librelaunch: %s\n", error->message);
		return EXIT_FAILURE;
	}
	/* logging.level / logging.file for everything that follows */
	launch_log_setup(config);

	app = launch_app_new(config);
	register_builtin_frontends(app);
	registry = launch_app_get_frontends(app);

	if (opt_list_frontends)
		return list_frontends(app);

	/*
	 * Choose the frontend: --daemon / --frontend, then a CLI verb as the
	 * first argument, then $LAUNCH_FRONTEND / ui.frontend / gtk with a
	 * fallback when there is no display.
	 */
	if (opt_daemon && opt_frontend == NULL)
		opt_frontend = g_strdup("daemon");
	if (opt_picker)
	{
		/* the GTK frontend reads --picker from its own arguments */
		gchar **with_picker = g_new0(gchar *, argc + 2);
		gint i;

		if (opt_frontend == NULL)
			opt_frontend = g_strdup("gtk");
		with_picker[0] = argv[0];
		with_picker[1] = (gchar *)"--picker";
		for (i = 1; i < argc; i++)
			with_picker[i + 1] = argv[i];
		argv = with_picker;
		argc++;
	}
	frontend = NULL;
	if (opt_frontend == NULL && argc > 1)
	{
		frontend = launch_frontend_registry_lookup_verb(registry, argv[1]);
		if (frontend == NULL && argv[1][0] != '-')
		{
			g_printerr("librelaunch: unknown command '%s' (see --help)\n", argv[1]);
			return 2;
		}
	}
	if (frontend == NULL)
		frontend = launch_frontend_registry_select(registry, opt_frontend, config->ui.frontend, &notice, &error);
	if (frontend == NULL)
	{
		g_printerr("librelaunch: %s\n", error->message);
		return EXIT_FAILURE;
	}
	if (notice != NULL)
		g_printerr("librelaunch: %s\n", notice);

	return launch_frontend_run(frontend, app, argc, argv);
}
