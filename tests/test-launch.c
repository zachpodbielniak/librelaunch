/* test-launch.c - commands, providers, the launch pipeline, sessions, scans
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Launches only scripts written into a scratch directory; scans only
 * fixture desktop entries and AppImages.  systemd scopes are switched off
 * (the sandbox has no user manager).
 */

#include <signal.h>
#include <unistd.h>
#include "launch-test-util.h"

/* writes an executable script and returns its path */
static gchar *
write_script(
	const gchar *dir,
	const gchar *name,
	const gchar *body
){
	g_autofree gchar *text = NULL;
	gchar *path;

	path = g_build_filename(dir, name, NULL);
	text = g_strdup_printf("#!/bin/sh\n%s\n", body);
	g_assert_true(g_file_set_contents(path, text, -1, NULL));
	g_assert_cmpint(g_chmod(path, 0755), ==, 0);
	return path;
}

static gchar *
read_file(
	const gchar *path
){
	gchar *text;

	text = NULL;
	g_file_get_contents(path, &text, NULL, NULL);
	return text;
}

/* -- LaunchCommand ----------------------------------------------------------- */

static void
test_command(
	void
){
	g_autoptr(LaunchCommand) command = NULL;
	g_autoptr(LaunchCommand) copy = NULL;
	g_autoptr(GError) error = NULL;
	g_auto(GStrv) argv = NULL;
	g_auto(GStrv) envp = NULL;
	g_autofree gchar *line = NULL;
	const gchar *prefix[] = { "gamemoderun", NULL };
	const gchar *base[] = { "HOME=/h", "DROPME=1", NULL };

	command = launch_command_new_from_string("/games/run 'with space' --flag", &error);
	g_assert_no_error(error);
	g_assert_cmpuint(launch_command_get_n_args(command), ==, 3);
	launch_command_prepend_strv(command, prefix);
	launch_command_append(command, "x");
	launch_command_set_env(command, "DXVK_HUD", "fps");
	launch_command_unset_env(command, "DROPME");
	launch_command_set_cwd(command, "/games");
	argv = launch_command_get_argv(command);
	g_assert_cmpstr(argv[0], ==, "gamemoderun");
	g_assert_cmpstr(argv[2], ==, "with space");
	g_assert_cmpstr(launch_command_get_program(command), ==, "gamemoderun");

	envp = launch_command_build_envp(command, base);
	g_assert_cmpstr(g_environ_getenv(envp, "DXVK_HUD"), ==, "fps");
	g_assert_null(g_environ_getenv(envp, "DROPME"));
	g_assert_cmpstr(g_environ_getenv(envp, "HOME"), ==, "/h");

	line = launch_command_to_string(command);
	g_assert_cmpstr(line, ==, "cd /games && env DXVK_HUD=fps -u DROPME gamemoderun /games/run 'with space' --flag x");

	copy = launch_command_copy(command);
	launch_command_append(copy, "only-in-copy");
	g_assert_cmpuint(launch_command_get_n_args(copy), ==, launch_command_get_n_args(command) + 1);

	g_assert_null(launch_command_new_from_string("broken 'quote", &error));
	g_assert_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID);
}

static void
test_wrappers(
	void
){
	g_autoptr(GError) error = NULL;
	g_auto(GStrv) a = NULL;
	g_auto(GStrv) b = NULL;
	g_auto(GStrv) c = NULL;
	g_auto(GStrv) d = NULL;

	a = launch_wrapper_to_argv("gamemode", &error);
	g_assert_cmpstr(a[0], ==, "gamemoderun");
	g_assert_null(a[1]);
	b = launch_wrapper_to_argv("gamescope -W 2560 -H 1440 -f", &error);
	g_assert_cmpuint(g_strv_length(b), ==, 7);
	g_assert_cmpstr(b[6], ==, "--");
	c = launch_wrapper_to_argv("gamescope -f --", &error);
	g_assert_cmpuint(g_strv_length(c), ==, 3);
	d = launch_wrapper_to_argv("strangle 60", &error);
	g_assert_cmpstr(d[1], ==, "60");
	g_assert_null(launch_wrapper_to_argv("'", &error));
	g_assert_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID);
}

/* Desktop Entry Exec= field codes */
static void
test_desktop_exec(
	void
){
	g_autoptr(GError) error = NULL;
	g_auto(GStrv) argv = NULL;

	argv = launch_desktop_exec_to_argv("foo --x %U %i --name=%c 100%% \"a b\" %k", "Foo", "foo-icon", "/a/foo.desktop",
	                                   &error);
	g_assert_no_error(error);
	g_assert_cmpstr(argv[0], ==, "foo");
	g_assert_cmpstr(argv[1], ==, "--x");
	g_assert_cmpstr(argv[2], ==, "--icon");
	g_assert_cmpstr(argv[3], ==, "foo-icon");
	g_assert_cmpstr(argv[4], ==, "--name=");
	g_assert_cmpstr(argv[5], ==, "100%");
	g_assert_cmpstr(argv[6], ==, "a b");
	g_assert_cmpstr(argv[7], ==, "/a/foo.desktop");
	g_assert_null(argv[8]);
	g_assert_null(launch_desktop_exec_to_argv("%U", NULL, NULL, NULL, &error));
	g_assert_error(error, LAUNCH_ERROR, LAUNCH_ERROR_PROVIDER);
}

/* -- AppImage parsing ----------------------------------------------------------- */

static void
test_appimage_titles(
	void
){
	const gchar *cases[][2] = {
		{ "Krita-5.2.2-x86_64.AppImage", "Krita" },
		{ "Obsidian-1.5.3.AppImage", "Obsidian" },
		{ "/apps/super_tux_kart-v1.4-aarch64.appimage", "super tux kart" },
		{ "MyApp.AppImage", "MyApp" },
		{ "2048-x86_64.AppImage", "2048" },
	};
	guint i;

	for (i = 0; i < G_N_ELEMENTS(cases); i++)
	{
		g_autofree gchar *title = launch_appimage_title_from_filename(cases[i][0]);

		g_assert_cmpstr(title, ==, cases[i][1]);
	}
}

/* builds an AppImage-shaped file: /bin/true's ELF with a squashfs after it */
static gchar *
build_fake_appimage(
	const gchar *dir
){
	g_autofree gchar *mksquashfs = NULL;
	g_autofree gchar *unsquashfs = NULL;
	g_autofree gchar *root = NULL;
	g_autofree gchar *image = NULL;
	g_autofree gchar *elf = NULL;
	g_autofree gchar *squash = NULL;
	g_autofree gchar *path = NULL;
	gsize elf_len;
	gsize squash_len;
	GString *joined;
	const gchar *argv[6];
	gchar *ret;

	mksquashfs = g_find_program_in_path("mksquashfs");
	unsquashfs = g_find_program_in_path("unsquashfs");
	if (mksquashfs == NULL || unsquashfs == NULL)
		return NULL;

	root = g_build_filename(dir, "appdir", NULL);
	g_assert_cmpint(g_mkdir_with_parents(root, 0700), ==, 0);
	path = g_build_filename(root, "bouncer.desktop", NULL);
	g_assert_true(g_file_set_contents(path,
		"[Desktop Entry]\nType=Application\nName=Bouncy Castle\nComment=A test game\n"
		"Exec=bouncer\nIcon=bouncer\nCategories=Game;\n", -1, NULL));
	g_free(path);
	path = g_build_filename(root, "bouncer.png", NULL);
	g_assert_true(g_file_set_contents(path, "\x89PNG fake icon bytes", -1, NULL));
	g_free(path);
	path = g_build_filename(root, ".DirIcon", NULL);
	g_assert_cmpint(symlink("bouncer.png", path), ==, 0);

	image = g_build_filename(dir, "payload.squashfs", NULL);
	argv[0] = mksquashfs;
	argv[1] = root;
	argv[2] = image;
	argv[3] = "-quiet";
	argv[4] = "-noappend";
	argv[5] = NULL;
	g_assert_cmpint(launch_test_run(argv, NULL, NULL), ==, 0);

	/* runtime (an ELF) + payload */
	g_assert_true(g_file_get_contents("/bin/true", &elf, &elf_len, NULL));
	g_assert_true(g_file_get_contents(image, &squash, &squash_len, NULL));
	joined = g_string_new_len(elf, elf_len);
	g_string_append_len(joined, squash, squash_len);
	ret = g_build_filename(dir, "Bouncer-1.0-x86_64.AppImage", NULL);
	g_assert_true(g_file_set_contents(ret, joined->str, joined->len, NULL));
	g_assert_cmpint(g_chmod(ret, 0755), ==, 0);
	g_string_free(joined, TRUE);
	return ret;
}

static void
test_appimage_scan(
	void
){
	g_autofree gchar *dir = NULL;
	g_autofree gchar *appimage = NULL;
	g_autoptr(LaunchConfig) config = NULL;
	g_autoptr(LaunchProvider) provider = NULL;
	g_autoptr(GPtrArray) results = NULL;
	g_autoptr(GError) error = NULL;
	LaunchScanResult *result;
	goffset offset;
	const gchar *dirs[2];

	dir = launch_test_tmpdir();
	appimage = build_fake_appimage(dir);
	if (appimage == NULL)
	{
		g_test_skip("squashfs-tools are not installed");
		launch_test_rmdir(dir);
		return;
	}
	g_assert_true(launch_appimage_get_payload_offset(appimage, &offset, &error));
	g_assert_no_error(error);
	g_assert_cmpint(offset, >, 0);
	g_assert_false(launch_appimage_get_payload_offset(LAUNCH_TEST_FIXTURES "/../test-launch.c", &offset, &error));
	g_clear_error(&error);

	config = launch_config_new();
	dirs[0] = dir;
	dirs[1] = NULL;
	g_assert_true(launch_config_set_string_list(config, "providers.appimage.dirs", dirs, &error));
	provider = launch_appimage_provider_new(config);
	results = launch_importer_scan(LAUNCH_IMPORTER(provider), NULL, &error);
	g_assert_no_error(error);
	g_assert_cmpuint(results->len, ==, 1);
	result = g_ptr_array_index(results, 0);
	g_assert_cmpstr(result->title, ==, "Bouncy Castle");
	g_assert_cmpstr(result->description, ==, "A test game");
	g_assert_cmpint(result->kind, ==, LAUNCH_ITEM_KIND_GAME);
	g_assert_cmpstr(result->provider_ref, ==, appimage);
	g_assert_nonnull(result->icon);
	{
		g_autofree gchar *icon = read_file(result->icon);
		g_assert_cmpstr(icon, ==, "\x89PNG fake icon bytes");
	}
	launch_test_rmdir(dir);
}

/* -- the pipeline ----------------------------------------------------------------- */

typedef struct
{
	gchar         *dir;
	LaunchConfig  *config;
	LaunchLibrary *library;
	LaunchService *service;
	GMainLoop     *loop;
} Fixture;

static void
fixture_setup(
	Fixture       *f,
	gconstpointer  data
){
	g_autoptr(GError) error = NULL;
	g_autofree gchar *db = NULL;
	g_autofree gchar *logs = NULL;

	(void)data;
	f->dir = launch_test_tmpdir();
	db = g_build_filename(f->dir, "library.db", NULL);
	logs = g_build_filename(f->dir, "logs", NULL);
	f->config = launch_config_new();
	g_assert_true(launch_config_set_string(f->config, "launch.log_dir", logs, &error));
	g_assert_true(launch_config_set_int(f->config, "launch.kill_timeout", 2, &error));
	f->library = launch_library_open(db, &error);
	g_assert_no_error(error);
	f->service = launch_service_new(f->config, f->library);
	launch_service_set_uses_scopes(f->service, FALSE);
	f->loop = g_main_loop_new(NULL, FALSE);
}

static void
fixture_teardown(
	Fixture       *f,
	gconstpointer  data
){
	(void)data;
	g_clear_object(&f->service);
	g_clear_object(&f->library);
	g_clear_object(&f->config);
	g_main_loop_unref(f->loop);
	launch_test_rmdir(f->dir);
	g_free(f->dir);
}

/* adds a "path" item for @program and returns it (borrowed) */
static LaunchItem *
add_program(
	Fixture     *f,
	const gchar *title,
	const gchar *program
){
	g_autoptr(LaunchItem) item = NULL;
	g_autoptr(GError) error = NULL;

	item = launch_item_new(title, LAUNCH_ITEM_KIND_GAME, LAUNCH_PROVIDER_PATH, program);
	g_assert_true(launch_library_add_item(f->library, item, NULL, &error));
	g_assert_no_error(error);
	return launch_library_get_item_by_id(f->library, launch_item_get_id(item));
}

static void
test_pipeline(
	Fixture       *f,
	gconstpointer  data
){
	g_autoptr(LaunchProfile) profile = NULL;
	g_autoptr(LaunchCommand) command = NULL;
	g_autoptr(GError) error = NULL;
	g_autofree gchar *program = NULL;
	g_auto(GStrv) argv = NULL;
	const gchar *wrappers[] = { "gamemode", "gamescope -f", NULL };
	const gchar *args[] = { "--fullscreen", NULL };
	const gchar *env[] = { "DXVK_HUD=fps", NULL };
	LaunchItem *item;

	(void)data;
	program = write_script(f->dir, "game.sh", "exit 0");
	item = add_program(f, "Game", program);

	/* the default profile: just the program, plus identity variables */
	command = launch_service_build_command(f->service, item, NULL, &error);
	g_assert_no_error(error);
	argv = launch_command_get_argv(command);
	g_assert_cmpstr(argv[0], ==, program);
	g_assert_null(argv[1]);
	g_assert_null(launch_command_get_env(command, "LAUNCH_ITEM_TITLE"));
	g_clear_pointer(&command, launch_command_unref);
	g_clear_pointer(&argv, g_strfreev);

	/* everything at once */
	profile = launch_profile_new("full");
	launch_profile_set_wrappers(profile, wrappers);
	launch_profile_set_args(profile, args);
	launch_profile_set_env(profile, env);
	launch_profile_set_sandbox(profile, "nonet");
	launch_profile_set_gpu(profile, "dgpu");
	launch_profile_set_pre_launch(profile, "echo pre");
	launch_profile_set_working_dir(profile, "~/games");
	command = launch_service_build_command(f->service, item, profile, &error);
	g_assert_no_error(error);
	argv = launch_command_get_argv(command);
	/* sh -c PRE name, bwrap ... --, gamemoderun, gamescope -f --, program, args */
	g_assert_cmpstr(argv[0], ==, "/bin/sh");
	g_assert_cmpstr(argv[2], ==, "echo pre\nexec \"$@\"");
	g_assert_cmpstr(argv[4], ==, "bwrap");
	g_assert_cmpstr(argv[10], ==, "--");
	g_assert_cmpstr(argv[11], ==, "gamemoderun");
	g_assert_cmpstr(argv[12], ==, "gamescope");
	g_assert_cmpstr(argv[14], ==, "--");
	g_assert_cmpstr(argv[15], ==, program);
	g_assert_cmpstr(argv[16], ==, "--fullscreen");
	g_assert_cmpstr(launch_command_get_env(command, "DXVK_HUD"), ==, "fps");
	g_assert_cmpstr(launch_command_get_env(command, "DRI_PRIME"), ==, "1");
	g_assert_true(g_str_has_suffix(launch_command_get_cwd(command), "/games"));
	g_clear_pointer(&command, launch_command_unref);

	/* bad settings fail before anything runs */
	launch_profile_set_sandbox(profile, "chroot");
	g_assert_null(launch_service_build_command(f->service, item, profile, &error));
	g_assert_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID);
	g_clear_error(&error);
	launch_profile_set_sandbox(profile, "podman:fedora");
	g_assert_null(launch_service_build_command(f->service, item, profile, &error));
	g_assert_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NOT_SUPPORTED);
	g_clear_error(&error);
	launch_profile_set_sandbox(profile, "");
	/* a runner that is not installed is named in the error */
	launch_profile_set_runner(profile, "proton:no-such-proton");
	g_assert_null(launch_service_build_command(f->service, item, profile, &error));
	g_assert_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NOT_FOUND);
	g_clear_error(&error);

	/* a missing program is reported by the provider */
	{
		LaunchItem *gone = add_program(f, "Gone", "/nonexistent/program");

		g_assert_null(launch_service_build_command(f->service, gone, NULL, &error));
		g_assert_error(error, LAUNCH_ERROR, LAUNCH_ERROR_PROVIDER);
	}
}

/* a ROM launched through an emulator item, with and without {file} */
/*
 * the "link" provider opens a URI or a file with xdg-open: a URI goes as
 * it is, a file is expanded and must exist, an empty reference is refused
 */
static void
test_link(
	Fixture       *f,
	gconstpointer  data
){
	g_autoptr(LaunchItem) web = NULL;
	g_autoptr(LaunchItem) file = NULL;
	g_autoptr(LaunchItem) missing = NULL;
	g_autoptr(LaunchItem) empty = NULL;
	g_autoptr(LaunchCommand) command = NULL;
	g_autoptr(GError) error = NULL;
	g_autofree gchar *path = NULL;
	g_auto(GStrv) argv = NULL;

	(void)data;
	web = launch_item_new("Docs", LAUNCH_ITEM_KIND_LINK, LAUNCH_PROVIDER_LINK, "https://example.org/docs?a=1");
	command = launch_service_build_command(f->service, web, NULL, &error);
	g_assert_no_error(error);
	argv = launch_command_get_argv(command);
	g_assert_cmpstr(argv[0], ==, "xdg-open");
	g_assert_cmpstr(argv[1], ==, "https://example.org/docs?a=1");
	g_assert_null(argv[2]);
	g_clear_pointer(&command, launch_command_unref);
	g_clear_pointer(&argv, g_strfreev);

	path = write_script(f->dir, "manual.txt", "exit 0");
	file = launch_item_new("Manual", LAUNCH_ITEM_KIND_LINK, LAUNCH_PROVIDER_LINK, path);
	command = launch_service_build_command(f->service, file, NULL, &error);
	g_assert_no_error(error);
	argv = launch_command_get_argv(command);
	g_assert_cmpstr(argv[1], ==, path);
	g_clear_pointer(&command, launch_command_unref);

	missing = launch_item_new("Gone", LAUNCH_ITEM_KIND_LINK, LAUNCH_PROVIDER_LINK, "/nonexistent/librelaunch.pdf");
	command = launch_service_build_command(f->service, missing, NULL, &error);
	g_assert_null(command);
	g_assert_error(error, LAUNCH_ERROR, LAUNCH_ERROR_PROVIDER);
	g_clear_error(&error);

	empty = launch_item_new("Nothing", LAUNCH_ITEM_KIND_LINK, LAUNCH_PROVIDER_LINK, "");
	command = launch_service_build_command(f->service, empty, NULL, &error);
	g_assert_null(command);
	g_assert_error(error, LAUNCH_ERROR, LAUNCH_ERROR_PROVIDER);
}

/* the issues of one item, as "kind" nicks joined by "," */
static gchar *
issues_of(
	GPtrArray   *issues,
	LaunchItem  *item
){
	GString *out = g_string_new(NULL);
	guint i;

	for (i = 0; i < issues->len; i++)
	{
		LaunchHealthIssue *issue = g_ptr_array_index(issues, i);

		if (g_strcmp0(issue->item_id, launch_item_get_id(item)) == 0)
			g_string_append_printf(out, "%s%s", out->len > 0 ? "," : "",
			                       launch_enum_to_nick(LAUNCH_TYPE_HEALTH_KIND, issue->kind));
	}
	return g_string_free(out, FALSE);
}

/*
 * health: a gone program cannot launch; games need covers (a cover whose
 * file is gone counts), apps do not; titles equal but for case and
 * punctuation are duplicates of the first; hidden and media items are
 * never checked
 */
static void
test_health(
	Fixture       *f,
	gconstpointer  data
){
	g_autoptr(GPtrArray) issues = NULL;
	g_autoptr(GError) error = NULL;
	g_autoptr(LaunchItem) film = NULL;
	g_autofree gchar *program = NULL;
	g_autofree gchar *bare_p = NULL;
	g_autofree gchar *stale_p = NULL;
	g_autofree gchar *twin_p = NULL;
	g_autofree gchar *app_p = NULL;
	g_autofree gchar *cover = NULL;
	g_autofree gchar *gone_cover = NULL;
	g_autofree gchar *text = NULL;
	LaunchItem *fine;
	LaunchItem *broken;
	LaunchItem *bare;
	LaunchItem *stale;
	LaunchItem *twin;
	LaunchItem *hidden;
	LaunchItem *app;
	LaunchHealthIssue *dup = NULL;
	guint i;

	(void)data;
	program = write_script(f->dir, "game.sh", "exit 0");
	/* one program per item: the library keeps references unique */
	bare_p = write_script(f->dir, "bare.sh", "exit 0");
	stale_p = write_script(f->dir, "stale.sh", "exit 0");
	twin_p = write_script(f->dir, "twin.sh", "exit 0");
	app_p = write_script(f->dir, "app.sh", "exit 0");
	cover = write_script(f->dir, "cover.png", "not really a png");
	gone_cover = g_build_filename(f->dir, "gone.png", NULL);

	fine = add_program(f, "Half-Life 2", program);
	g_assert_true(launch_library_set_artwork(f->library, launch_item_get_id(fine), LAUNCH_ARTWORK_COVER, cover, NULL,
	                                         NULL, &error));
	broken = add_program(f, "Broken", "/nonexistent/librelaunch/game");
	bare = add_program(f, "Bare", bare_p);
	stale = add_program(f, "Stale", stale_p);
	g_assert_true(launch_library_set_artwork(f->library, launch_item_get_id(stale), LAUNCH_ARTWORK_COVER, gone_cover,
	                                         NULL, NULL, &error));
	twin = add_program(f, "half life 2!", twin_p);
	g_assert_true(launch_library_set_artwork(f->library, launch_item_get_id(twin), LAUNCH_ARTWORK_COVER, cover, NULL,
	                                         NULL, &error));
	hidden = add_program(f, "Hidden", "/nonexistent/librelaunch/other");
	launch_item_set_hidden(hidden, TRUE);
	g_assert_true(launch_library_save_item(f->library, hidden, &error));
	app = add_program(f, "Some App", app_p);
	launch_item_set_kind(app, LAUNCH_ITEM_KIND_APP);
	g_assert_true(launch_library_save_item(f->library, app, &error));
	film = launch_item_new("Film", LAUNCH_ITEM_KIND_MOVIE, "jellyfin", "nowhere:1");
	g_assert_true(launch_library_add_item(f->library, film, NULL, &error));
	g_assert_no_error(error);

	issues = launch_service_check_health(f->service);
	text = issues_of(issues, broken);
	g_assert_cmpstr(text, ==, "cannot-launch,no-cover");
	g_free(text);
	text = issues_of(issues, bare);
	g_assert_cmpstr(text, ==, "no-cover");
	g_free(text);
	text = issues_of(issues, stale);
	g_assert_cmpstr(text, ==, "no-cover");
	g_free(text);
	/* of the two equal titles, the later in library order is the duplicate */
	{
		g_autofree gchar *a = issues_of(issues, fine);
		g_autofree gchar *b = issues_of(issues, twin);

		g_assert_true((g_strcmp0(a, "duplicate") == 0 && g_strcmp0(b, "") == 0) ||
		              (g_strcmp0(a, "") == 0 && g_strcmp0(b, "duplicate") == 0));
	}
	text = issues_of(issues, hidden);
	g_assert_cmpstr(text, ==, "");
	g_free(text);
	text = issues_of(issues, app);
	g_assert_cmpstr(text, ==, "");
	g_free(text);
	text = issues_of(issues, launch_library_get_item_by_id(f->library, launch_item_get_id(film)));
	g_assert_cmpstr(text, ==, "");

	/* the duplicate names the first, and says which */
	for (i = 0; i < issues->len; i++)
		if (((LaunchHealthIssue *)g_ptr_array_index(issues, i))->kind == LAUNCH_HEALTH_DUPLICATE)
			dup = g_ptr_array_index(issues, i);
	g_assert_nonnull(dup);
	if (g_strcmp0(dup->item_id, launch_item_get_id(twin)) == 0)
	{
		g_assert_cmpstr(dup->other_id, ==, launch_item_get_id(fine));
		g_assert_nonnull(strstr(dup->message, "\"Half-Life 2\""));
	}
	else
	{
		g_assert_cmpstr(dup->other_id, ==, launch_item_get_id(twin));
		g_assert_nonnull(strstr(dup->message, "\"half life 2!\""));
	}

	/* the issue boxed type copies */
	{
		g_autoptr(LaunchHealthIssue) copy = launch_health_issue_copy(dup);

		g_assert_cmpstr(copy->other_id, ==, dup->other_id);
		g_assert_cmpint(copy->kind, ==, LAUNCH_HEALTH_DUPLICATE);
	}
}

static void
test_via(
	Fixture       *f,
	gconstpointer  data
){
	g_autoptr(LaunchProfile) emu_profile = NULL;
	g_autoptr(LaunchProfile) rom_profile = NULL;
	g_autoptr(LaunchCommand) command = NULL;
	g_autoptr(GError) error = NULL;
	g_autofree gchar *emulator = NULL;
	g_auto(GStrv) argv = NULL;
	const gchar *emu_args[] = { "-L", "/cores/snes.so", NULL };
	const gchar *templ_args[] = { "--rom={file}", "--fast", NULL };
	LaunchItem *emu;
	LaunchItem *rom;

	(void)data;
	emulator = write_script(f->dir, "retroarch", "exit 0");
	emu = add_program(f, "RetroArch", emulator);
	emu_profile = launch_library_get_default_profile(f->library, launch_item_get_id(emu));
	launch_profile_set_args(emu_profile, emu_args);
	g_assert_true(launch_library_save_profile(f->library, launch_item_get_id(emu), emu_profile, &error));

	rom = add_program(f, "Super Game", "/roms/super game.sfc");
	rom_profile = launch_library_get_default_profile(f->library, launch_item_get_id(rom));
	launch_profile_set_via_item(rom_profile, launch_item_get_id(emu));
	g_assert_true(launch_library_save_profile(f->library, launch_item_get_id(rom), rom_profile, &error));
	g_assert_no_error(error);

	command = launch_service_build_command(f->service, rom, NULL, &error);
	g_assert_no_error(error);
	argv = launch_command_get_argv(command);
	g_assert_cmpstr(argv[0], ==, emulator);
	g_assert_cmpstr(argv[2], ==, "/cores/snes.so");
	g_assert_cmpstr(argv[3], ==, "/roms/super game.sfc");
	g_clear_pointer(&argv, g_strfreev);
	g_clear_pointer(&command, launch_command_unref);

	/* {file} places the ROM where the emulator wants it */
	launch_profile_set_args(emu_profile, templ_args);
	g_assert_true(launch_library_save_profile(f->library, launch_item_get_id(emu), emu_profile, &error));
	command = launch_service_build_command(f->service, rom, NULL, &error);
	g_assert_no_error(error);
	argv = launch_command_get_argv(command);
	g_assert_cmpstr(argv[1], ==, "--rom=/roms/super game.sfc");
	g_assert_cmpstr(argv[2], ==, "--fast");
	g_assert_null(argv[3]);
}

/* quits the loop when a session ends */
static void
on_session_ended(
	LaunchService *service,
	LaunchSession *session,
	gpointer       user_data
){
	(void)service;
	(void)session;
	g_main_loop_quit(((Fixture *)user_data)->loop);
}

static gboolean
on_timeout(
	gpointer user_data
){
	g_error("timed out waiting for a session (%s)", (const gchar *)user_data);
	return G_SOURCE_REMOVE;
}

/* a real launch: output captured, exit status, history, playtime, post-exit */
static void
test_launch_and_record(
	Fixture       *f,
	gconstpointer  data
){
	g_autoptr(LaunchProfile) profile = NULL;
	g_autoptr(GPtrArray) history = NULL;
	g_autoptr(GError) error = NULL;
	g_autofree gchar *program = NULL;
	g_autofree gchar *marker = NULL;
	g_autofree gchar *post = NULL;
	g_autofree gchar *output = NULL;
	g_autofree gchar *marked = NULL;
	LaunchSession *session;
	LaunchItem *item;
	guint timeout;

	(void)data;
	program = write_script(f->dir, "game.sh", "echo \"hello from $LAUNCH_ITEM_TITLE $1\"\necho oops >&2\nexit 3");
	marker = g_build_filename(f->dir, "post-exit.txt", NULL);
	item = add_program(f, "Exit Three", program);
	profile = launch_library_get_default_profile(f->library, launch_item_get_id(item));
	{
		const gchar *args[] = { "ARG", NULL };

		launch_profile_set_args(profile, args);
	}
	post = g_strdup_printf("echo \"$LAUNCH_EXIT_STATUS\" > '%s'", marker);
	launch_profile_set_post_exit(profile, post);
	g_assert_true(launch_library_save_profile(f->library, launch_item_get_id(item), profile, &error));

	g_signal_connect(f->service, "session-ended", G_CALLBACK(on_session_ended), f);
	session = launch_service_launch(f->service, item, NULL, &error);
	g_assert_no_error(error);
	g_assert_nonnull(session);
	g_object_ref(session);
	g_assert_cmpint(launch_session_get_state(session), ==, LAUNCH_SESSION_RUNNING);
	g_assert_cmpint(launch_session_get_pid(session), >, 0);
	g_assert_true(launch_service_find_session(f->service, launch_item_get_id(item)) == session);
	g_assert_cmpuint(launch_item_get_launch_count(item), ==, 1);
	g_assert_cmpint(launch_item_get_last_played(item), >, 0);

	timeout = g_timeout_add_seconds(20, on_timeout, (gpointer)"exit three");
	g_main_loop_run(f->loop);
	g_source_remove(timeout);

	g_assert_cmpint(launch_session_get_state(session), ==, LAUNCH_SESSION_EXITED);
	g_assert_cmpint(launch_session_get_exit_status(session), ==, 3);
	g_assert_cmpuint(g_list_model_get_n_items(launch_service_get_sessions(f->service)), ==, 0);

	output = read_file(launch_session_get_log_path(session));
	g_assert_nonnull(strstr(output, "hello from Exit Three ARG"));
	g_assert_nonnull(strstr(output, "oops"));

	history = launch_library_list_sessions(f->library, launch_item_get_id(item), 0);
	g_assert_cmpuint(history->len, ==, 1);
	g_assert_cmpint(((LaunchSessionRecord *)g_ptr_array_index(history, 0))->exit_status, ==, 3);
	g_assert_cmpint(((LaunchSessionRecord *)g_ptr_array_index(history, 0))->ended, >, 0);

	/* post-exit runs asynchronously: give it a moment */
	{
		gint i;

		for (i = 0; i < 100 && !g_file_test(marker, G_FILE_TEST_EXISTS); i++)
		{
			g_main_context_iteration(NULL, FALSE);
			g_usleep(20000);
		}
	}
	marked = read_file(marker);
	g_assert_cmpstr(marked, ==, "3\n");
	g_object_unref(session);
}

/* stop: SIGTERM ends it with 128 + 15 */
static void
test_stop(
	Fixture       *f,
	gconstpointer  data
){
	g_autoptr(GError) error = NULL;
	g_autofree gchar *program = NULL;
	LaunchSession *session;
	LaunchItem *item;
	guint timeout;

	(void)data;
	program = write_script(f->dir, "forever.sh", "exec sleep 60");
	item = add_program(f, "Forever", program);
	g_signal_connect(f->service, "session-ended", G_CALLBACK(on_session_ended), f);
	session = launch_service_launch(f->service, item, NULL, &error);
	g_assert_no_error(error);
	g_object_ref(session);
	g_assert_true(launch_service_stop(f->service, session, FALSE, &error));

	timeout = g_timeout_add_seconds(20, on_timeout, (gpointer)"stop");
	g_main_loop_run(f->loop);
	g_source_remove(timeout);
	g_assert_cmpint(launch_session_get_exit_status(session), ==, 128 + SIGTERM);
	g_object_unref(session);
}

/* -- scans ------------------------------------------------------------------------- */

static void
write_desktop(
	const gchar *dir,
	const gchar *name,
	const gchar *body
){
	g_autofree gchar *path = NULL;

	g_assert_cmpint(g_mkdir_with_parents(dir, 0700), ==, 0);
	path = g_build_filename(dir, name, NULL);
	g_assert_true(g_file_set_contents(path, body, -1, NULL));
}

static void
on_scanned(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	Fixture *f;
	g_autoptr(GError) error = NULL;
	guint *counts;

	f = user_data;
	counts = g_object_get_data(G_OBJECT(source), "counts");
	g_assert_true(launch_service_scan_finish(LAUNCH_SERVICE(source), result, &counts[0], &counts[1], &error));
	g_assert_no_error(error);
	g_main_loop_quit(f->loop);
}

static void
scan(
	Fixture     *f,
	const gchar *provider,
	guint       *added,
	guint       *updated
){
	guint counts[2] = { 0, 0 };
	guint timeout;

	g_object_set_data(G_OBJECT(f->service), "counts", counts);
	launch_service_scan_async(f->service, provider, NULL, on_scanned, f);
	timeout = g_timeout_add_seconds(30, on_timeout, (gpointer)"scan");
	g_main_loop_run(f->loop);
	g_source_remove(timeout);
	*added = counts[0];
	*updated = counts[1];
}

static void
test_scan_system(
	Fixture       *f,
	gconstpointer  data
){
	g_autofree gchar *apps = NULL;
	g_autoptr(GError) error = NULL;
	LaunchItem *game;
	guint added;
	guint updated;

	(void)data;
	/* $XDG_DATA_HOME is the sandbox's: GIO finds these entries */
	apps = g_build_filename(g_get_user_data_dir(), "applications", NULL);
	write_desktop(apps, "test-game.desktop",
		"[Desktop Entry]\nType=Application\nName=Test Game\nComment=Shoot things\nExec=/bin/true %U\n"
		"Icon=test-game\nCategories=Game;ActionGame;\n");
	write_desktop(apps, "test-editor.desktop",
		"[Desktop Entry]\nType=Application\nName=Test Editor\nExec=/bin/true\nCategories=Utility;\n");
	write_desktop(apps, "test-hidden.desktop",
		"[Desktop Entry]\nType=Application\nName=Hidden\nExec=/bin/true\nNoDisplay=true\n");
	write_desktop(apps, "org.example.Flat.desktop",
		"[Desktop Entry]\nType=Application\nName=Flat\nExec=flatpak run org.example.Flat\nX-Flatpak=org.example.Flat\n");

	scan(f, LAUNCH_PROVIDER_SYSTEM, &added, &updated);
	g_assert_cmpuint(added, ==, 2);
	game = launch_library_find_item(f->library, LAUNCH_PROVIDER_SYSTEM, "test-game.desktop");
	g_assert_nonnull(game);
	g_assert_cmpint(launch_item_get_kind(game), ==, LAUNCH_ITEM_KIND_GAME);
	g_assert_cmpstr(launch_item_get_description(game), ==, "Shoot things");
	g_assert_cmpstr(launch_item_get_icon(game), ==, "test-game");
	g_assert_null(launch_library_find_item(f->library, LAUNCH_PROVIDER_SYSTEM, "test-hidden.desktop"));
	g_assert_null(launch_library_find_item(f->library, LAUNCH_PROVIDER_SYSTEM, "org.example.Flat.desktop"));

	/* the provider's command drops the %U */
	{
		g_autoptr(LaunchCommand) command = launch_service_build_command(f->service, game, NULL, &error);
		g_auto(GStrv) argv = NULL;

		g_assert_no_error(error);
		argv = launch_command_get_argv(command);
		g_assert_cmpstr(argv[0], ==, "/bin/true");
		g_assert_null(argv[1]);
	}

	/* a rename by the user survives a rescan; provider changes apply */
	launch_item_set_title(game, "My Shooter");
	g_assert_true(launch_library_save_item(f->library, game, &error));
	write_desktop(apps, "test-game.desktop",
		"[Desktop Entry]\nType=Application\nName=Test Game 2\nComment=Shoot more things\nExec=/bin/true\n"
		"Icon=test-game\nCategories=Game;\n");
	scan(f, LAUNCH_PROVIDER_SYSTEM, &added, &updated);
	g_assert_cmpuint(added, ==, 0);
	g_assert_cmpuint(updated, ==, 1);
	g_assert_cmpstr(launch_item_get_title(game), ==, "My Shooter");
	g_assert_cmpstr(launch_item_get_description(game), ==, "Shoot more things");

	/* an unchanged rescan changes nothing */
	scan(f, LAUNCH_PROVIDER_SYSTEM, &added, &updated);
	g_assert_cmpuint(added + updated, ==, 0);
}

static void
test_scan_flatpak(
	Fixture       *f,
	gconstpointer  data
){
	g_autoptr(LaunchProvider) provider = NULL;
	g_autoptr(GPtrArray) results = NULL;
	g_autoptr(GError) error = NULL;
	g_autofree gchar *user = NULL;
	g_autofree gchar *system = NULL;
	g_autoptr(LaunchItem) item = NULL;
	g_autoptr(LaunchCommand) command = NULL;
	g_autofree gchar *line = NULL;

	(void)data;
	user = g_build_filename(f->dir, "user-exports", NULL);
	system = g_build_filename(f->dir, "system-exports", NULL);
	write_desktop(user, "org.example.Writer.desktop",
		"[Desktop Entry]\nType=Application\nName=Writer\nExec=/usr/bin/flatpak run org.example.Writer\n"
		"X-Flatpak=org.example.Writer\n");
	write_desktop(system, "org.example.Game.desktop",
		"[Desktop Entry]\nType=Application\nName=Some Game\nExec=/usr/bin/flatpak run org.example.Game\n"
		"X-Flatpak=org.example.Game\nCategories=Game;\n");

	provider = g_object_new(g_type_from_name("LaunchFlatpakProvider"), "config", f->config, "user-dir", user,
	                        "system-dir", system, NULL);
	results = launch_importer_scan(LAUNCH_IMPORTER(provider), NULL, &error);
	g_assert_no_error(error);
	g_assert_cmpuint(results->len, ==, 2);

	item = launch_item_new("Some Game", LAUNCH_ITEM_KIND_GAME, LAUNCH_PROVIDER_FLATPAK, "system:org.example.Game");
	command = launch_provider_build_command(provider, item, NULL, &error);
	g_assert_no_error(error);
	line = launch_command_to_string(command);
	g_assert_cmpstr(line, ==, "flatpak run --system org.example.Game");

	/* turning an installation off in the config skips it */
	g_assert_true(launch_config_set_boolean(f->config, "providers.flatpak.system", FALSE, &error));
	g_clear_pointer(&results, g_ptr_array_unref);
	results = launch_importer_scan(LAUNCH_IMPORTER(provider), NULL, &error);
	g_assert_cmpuint(results->len, ==, 1);
}

gint
main(
	gint    argc,
	gchar **argv
){
	g_test_init(&argc, &argv, NULL);
	g_test_add_func("/launch/command", test_command);
	g_test_add_func("/launch/wrappers", test_wrappers);
	g_test_add_func("/launch/desktop-exec", test_desktop_exec);
	g_test_add_func("/launch/appimage-titles", test_appimage_titles);
	g_test_add_func("/launch/appimage-scan", test_appimage_scan);
#define ADD(path, fn) g_test_add(path, Fixture, NULL, fixture_setup, fn, fixture_teardown)
	ADD("/launch/pipeline", test_pipeline);
	ADD("/launch/link", test_link);
	ADD("/launch/health", test_health);
	ADD("/launch/via", test_via);
	ADD("/launch/launch-and-record", test_launch_and_record);
	ADD("/launch/stop", test_stop);
	ADD("/launch/scan-system", test_scan_system);
	ADD("/launch/scan-flatpak", test_scan_flatpak);
#undef ADD
	return g_test_run();
}
