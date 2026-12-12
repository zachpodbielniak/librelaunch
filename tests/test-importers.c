/* test-importers.c - Steam, Lutris, emulators, runners, source builds
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Every provider runs against a fake installation built in a scratch
 * directory: a Steam root with two libraries, a Lutris pga.db, a ROM
 * tree, Wine/Proton runner directories with stand-in scripts, and a
 * source tree with a Makefile.  Nothing touches the real ones.
 */

#include <sqlite3.h>
#include <sys/stat.h>

#include "launch-test-util.h"

typedef struct
{
	gchar         *dir;
	LaunchConfig  *config;
	LaunchLibrary *library;
	LaunchService *service;
	GMainLoop     *loop;
} Fixture;

static void
write_file(
	const gchar *path,
	const gchar *contents,
	gboolean     executable
){
	g_autofree gchar *dir = g_path_get_dirname(path);

	g_assert_cmpint(g_mkdir_with_parents(dir, 0700), ==, 0);
	g_assert_true(g_file_set_contents(path, contents, -1, NULL));
	if (executable)
		g_assert_cmpint(chmod(path, 0755), ==, 0);
}

static gchar *
in_dir(
	Fixture     *f,
	const gchar *relative
){
	return g_build_filename(f->dir, relative, NULL);
}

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
	db = in_dir(f, "library.db");
	logs = in_dir(f, "logs");
	f->config = launch_config_new();
	g_assert_true(launch_config_set_string(f->config, "launch.log_dir", logs, &error));
	g_assert_no_error(error);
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

/* scans one provider through the service and waits */
typedef struct
{
	GMainLoop *loop;
	guint      added;
	guint      updated;
	GError    *error;
} ScanWait;

static void
on_scanned(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	ScanWait *wait = user_data;

	launch_service_scan_finish(LAUNCH_SERVICE(source), result, &wait->added, &wait->updated, &wait->error);
	g_main_loop_quit(wait->loop);
}

static guint
scan(
	Fixture     *f,
	const gchar *provider
){
	ScanWait wait;

	memset(&wait, 0, sizeof(wait));
	wait.loop = f->loop;
	launch_service_scan_async(f->service, provider, NULL, on_scanned, &wait);
	g_main_loop_run(f->loop);
	g_assert_no_error(wait.error);
	return wait.added;
}

static LaunchItem *
find(
	Fixture     *f,
	const gchar *provider,
	const gchar *ref
){
	LaunchItem *item = launch_library_find_item(f->library, provider, ref);

	g_assert_nonnull(item);
	return item;
}

static gchar *
command_line(
	Fixture    *f,
	LaunchItem *item
){
	g_autoptr(GError) error = NULL;
	g_autoptr(LaunchCommand) command = launch_service_build_command(f->service, item, NULL, &error);

	g_assert_no_error(error);
	g_assert_nonnull(command);
	return launch_command_to_string(command);
}

/* -- VDF ------------------------------------------------------------------- */

static void
test_vdf(
	void
){
	g_autoptr(GError) error = NULL;
	g_autoptr(GVariant) root = NULL;
	g_autoptr(GVariant) block = NULL;
	g_autoptr(GVariant) bad = NULL;

	root = launch_vdf_parse("// a comment\n"
	                        "\"AppState\"\n{\n"
	                        "\t\"appid\"\t\t\"620\"\n"
	                        "\t\"name\"\t\t\"Portal \\\"2\\\"\"\n"
	                        "\tbare value\n"
	                        "\t\"UserConfig\" { \"language\" \"english\" }\n"
	                        "\t\"appid\" \"621\"\n"
	                        "}\n", &error);
	g_assert_no_error(error);
	g_assert_cmpstr(launch_vdf_lookup_string(root, "AppState/name"), ==, "Portal \"2\"");
	/* keys match case-insensitively; a repeated key keeps its last value */
	g_assert_cmpstr(launch_vdf_lookup_string(root, "appstate/APPID"), ==, "621");
	g_assert_cmpstr(launch_vdf_lookup_string(root, "AppState/bare"), ==, "value");
	g_assert_cmpstr(launch_vdf_lookup_string(root, "AppState/UserConfig/language"), ==, "english");
	g_assert_null(launch_vdf_lookup_string(root, "AppState/UserConfig"));
	g_assert_null(launch_vdf_lookup_string(root, "AppState/missing"));
	block = launch_vdf_lookup_dict(root, "AppState/UserConfig");
	g_assert_nonnull(block);

	bad = launch_vdf_parse("\"a\" { \"b\" \"c\"\n", &error);
	g_assert_null(bad);
	g_assert_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID);
}

/* -- Steam ----------------------------------------------------------------- */

static void
write_manifest(
	const gchar *library,
	const gchar *appid,
	const gchar *name,
	const gchar *flags
){
	g_autofree gchar *file = g_strdup_printf("appmanifest_%s.acf", appid);
	g_autofree gchar *path = g_build_filename(library, "steamapps", file, NULL);
	g_autofree gchar *text = g_strdup_printf("\"AppState\"\n{\n\t\"appid\"\t\t\"%s\"\n\t\"name\"\t\t\"%s\"\n"
	                                         "\t\"StateFlags\"\t\t\"%s\"\n\t\"installdir\"\t\t\"x\"\n}\n",
	                                         appid, name, flags);

	write_file(path, text, FALSE);
}

static void
test_steam(
	Fixture       *f,
	gconstpointer  data
){
	g_autoptr(GError) error = NULL;
	g_autofree gchar *root = in_dir(f, ".var/app/com.valvesoftware.Steam/.local/share/Steam");
	g_autofree gchar *second = in_dir(f, "games/SteamLibrary");
	g_autofree gchar *folders = NULL;
	g_autofree gchar *vdf_path = g_build_filename(root, "steamapps", "libraryfolders.vdf", NULL);
	g_autofree gchar *cover = g_build_filename(root, "appcache", "librarycache", "620", "library_600x900.jpg", NULL);
	g_autofree gchar *hero = g_build_filename(root, "appcache", "librarycache", "620", "library_hero.jpg", NULL);
	/* newer clients: one folder per image (ID/HASH/NAME), and a portrait
	 * capsule named library_capsule.jpg for some games */
	g_autofree gchar *hashed_cover = g_build_filename(root, "appcache", "librarycache", "1284210",
	                                                  "2f668681f454e467084672ccaf295212ccd09c8c",
	                                                  "library_600x900.jpg", NULL);
	g_autofree gchar *capsule = g_build_filename(root, "appcache", "librarycache", "3393110",
	                                             "145d58f9f8ffa48e6333b1dc3dd2ad7e9bf2b2b4", "library_capsule.jpg",
	                                             NULL);
	g_autofree gchar *wide = g_build_filename(root, "appcache", "librarycache", "3393110",
	                                          "9158481de1a45f3c05fa7f65a3446ac50f2a58e0", "library_header.jpg", NULL);
	g_autofree gchar *logo = g_build_filename(root, "appcache", "librarycache", "3393110",
	                                          "a2c34c7d49be382cab02328b5a416da30c47dd8f", "logo.png", NULL);
	g_autoptr(LaunchArtwork) hashed_art = NULL;
	g_autoptr(LaunchArtwork) capsule_art = NULL;
	g_autoptr(LaunchArtwork) logo_art = NULL;
	g_autofree gchar *line = NULL;
	g_autofree gchar *match = NULL;
	g_autoptr(LaunchArtwork) art = NULL;
	LaunchProvider *provider;
	LaunchItem *portal;

	(void)data;
	folders = g_strdup_printf("\"libraryfolders\"\n{\n\t\"0\"\n\t{\n\t\t\"path\"\t\t\"%s\"\n\t}\n"
	                          "\t\"1\"\n\t{\n\t\t\"path\"\t\t\"%s\"\n\t\t\"apps\" { \"70\" \"1\" }\n\t}\n}\n",
	                          root, second);
	write_file(vdf_path, folders, FALSE);
	write_manifest(root, "620", "Portal 2", "4");
	write_manifest(root, "1493710", "Proton Experimental", "4");     /* a tool */
	write_manifest(root, "400", "Portal", "2");                       /* not installed */
	write_manifest(second, "70", "Half-Life", "4");                   /* the second library */
	write_manifest(root, "1284210", "Guild Wars 2", "4");
	write_manifest(root, "3393110", "AION 2", "4");
	write_manifest(root, "4690330", "Legacy Steam Runtime", "4");     /* a tool */
	write_file(cover, "jpg", FALSE);
	write_file(hero, "jpg", FALSE);
	write_file(hashed_cover, "jpg", FALSE);
	write_file(capsule, "jpg", FALSE);
	write_file(wide, "jpg", FALSE);
	write_file(logo, "png", FALSE);
	g_assert_true(launch_config_set_string(f->config, "providers.steam.root", root, &error));

	g_assert_cmpuint(scan(f, LAUNCH_PROVIDER_STEAM), ==, 4);
	portal = find(f, LAUNCH_PROVIDER_STEAM, "620");
	find(f, LAUNCH_PROVIDER_STEAM, "70");
	g_assert_null(launch_library_find_item(f->library, LAUNCH_PROVIDER_STEAM, "1493710"));
	g_assert_null(launch_library_find_item(f->library, LAUNCH_PROVIDER_STEAM, "400"));
	g_assert_cmpstr(launch_item_get_title(portal), ==, "Portal 2");
	art = launch_library_get_artwork(f->library, launch_item_get_id(portal), LAUNCH_ARTWORK_COVER);
	g_assert_nonnull(art);
	g_assert_cmpstr(art->path, ==, cover);
	g_assert_null(launch_library_find_item(f->library, LAUNCH_PROVIDER_STEAM, "4690330"));
	/* the hashed layout; the portrait capsule before the wide header; a logo */
	hashed_art = launch_library_get_artwork(f->library, launch_item_get_id(find(f, LAUNCH_PROVIDER_STEAM, "1284210")),
	                                        LAUNCH_ARTWORK_COVER);
	g_assert_nonnull(hashed_art);
	g_assert_cmpstr(hashed_art->path, ==, hashed_cover);
	capsule_art = launch_library_get_artwork(f->library, launch_item_get_id(find(f, LAUNCH_PROVIDER_STEAM, "3393110")),
	                                         LAUNCH_ARTWORK_COVER);
	g_assert_nonnull(capsule_art);
	g_assert_cmpstr(capsule_art->path, ==, capsule);
	logo_art = launch_library_get_artwork(f->library, launch_item_get_id(find(f, LAUNCH_PROVIDER_STEAM, "3393110")),
	                                      LAUNCH_ARTWORK_LOGO);
	g_assert_nonnull(logo_art);
	g_assert_cmpstr(logo_art->path, ==, logo);

	/* the flatpak's Steam launches it, and the session follows the reaper */
	line = command_line(f, portal);
	g_assert_cmpstr(line, ==, "flatpak run com.valvesoftware.Steam -applaunch 620");
	provider = launch_provider_registry_lookup(launch_service_get_providers(f->service), LAUNCH_PROVIDER_STEAM);
	match = launch_provider_get_external_match(provider, portal);
	g_assert_cmpstr(match, ==, "AppId=620");

	/* a rescan adds nothing new */
	g_assert_cmpuint(scan(f, LAUNCH_PROVIDER_STEAM), ==, 0);
}

/* -- Lutris ---------------------------------------------------------------- */

static void
test_lutris(
	Fixture       *f,
	gconstpointer  data
){
	g_autoptr(GError) error = NULL;
	g_autofree gchar *db_path = in_dir(f, "lutris/pga.db");
	g_autofree gchar *cover = in_dir(f, "lutris/coverart/doom.jpg");
	g_autofree gchar *line = NULL;
	g_autofree gchar *match = NULL;
	g_autoptr(LaunchArtwork) art = NULL;
	LaunchProvider *provider;
	LaunchItem *doom;
	sqlite3 *db;

	(void)data;
	{
		g_autofree gchar *lutris_dir = in_dir(f, "lutris");

		g_assert_cmpint(g_mkdir_with_parents(lutris_dir, 0700), ==, 0);
	}
	g_assert_cmpint(sqlite3_open(db_path, &db), ==, SQLITE_OK);
	g_assert_cmpint(sqlite3_exec(db,
	                             "CREATE TABLE games (id INTEGER PRIMARY KEY, name TEXT, sortname TEXT, slug TEXT, "
	                             "runner TEXT, directory TEXT, installed INTEGER);"
	                             "INSERT INTO games VALUES (7, 'DOOM', 'doom', 'doom', 'wine', '/games/doom', 1);"
	                             "INSERT INTO games VALUES (8, 'Quake', 'quake', 'quake', 'linux', '', 0);",
	                             NULL, NULL, NULL), ==, SQLITE_OK);
	sqlite3_close(db);
	write_file(cover, "jpg", FALSE);
	g_assert_true(launch_config_set_string(f->config, "providers.lutris.database", db_path, &error));

	g_assert_cmpuint(scan(f, LAUNCH_PROVIDER_LUTRIS), ==, 1);
	doom = find(f, LAUNCH_PROVIDER_LUTRIS, "7");
	g_assert_null(launch_library_find_item(f->library, LAUNCH_PROVIDER_LUTRIS, "8"));
	art = launch_library_get_artwork(f->library, launch_item_get_id(doom), LAUNCH_ARTWORK_COVER);
	g_assert_nonnull(art);
	g_assert_cmpstr(art->path, ==, cover);
	line = command_line(f, doom);
	g_assert_cmpstr(line, ==, "lutris lutris:rungameid/7");
	provider = launch_provider_registry_lookup(launch_service_get_providers(f->service), LAUNCH_PROVIDER_LUTRIS);
	match = launch_provider_get_external_match(provider, doom);
	g_assert_cmpstr(match, ==, "/games/doom");
}

/* -- emulators ------------------------------------------------------------- */

static void
test_emulator(
	Fixture       *f,
	gconstpointer  data
){
	g_autoptr(GError) error = NULL;
	g_autofree gchar *roms = in_dir(f, "ROMs");
	g_autofree gchar *cores = in_dir(f, "cores");
	g_autofree gchar *snes_rom = in_dir(f, "ROMs/snes/Chrono Trigger (USA) [!].sfc");
	g_autofree gchar *nested = in_dir(f, "ROMs/gba/Favourites/Metroid Fusion (Europe).gba");
	g_autofree gchar *msx_rom = in_dir(f, "ROMs/msx/Aleste.rom");
	g_autofree gchar *cover = in_dir(f, "ROMs/snes/media/covers/Chrono Trigger (USA) [!].png");
	g_autofree gchar *core = in_dir(f, "cores/snes9x_libretro.so");
	g_autofree gchar *ref = NULL;
	g_autofree gchar *line = NULL;
	g_autofree gchar *expected = NULL;
	g_autofree gchar *msx_ref = NULL;
	g_autofree gchar *msx_line = NULL;
	g_autofree gchar *title = NULL;
	g_autoptr(LaunchCommand) missing = NULL;
	g_autoptr(LaunchArtwork) art = NULL;
	const gchar *rom_dirs[2];
	const gchar *core_dirs[2];
	const gchar *systems[2];
	LaunchItem *chrono;
	LaunchItem *fusion;

	(void)data;
	write_file(snes_rom, "rom", FALSE);
	write_file(nested, "rom", FALSE);
	write_file(msx_rom, "rom", FALSE);
	{
		g_autofree gchar *readme = in_dir(f, "ROMs/snes/readme.txt");

		write_file(readme, "not a rom", FALSE);
	}
	write_file(cover, "png", FALSE);
	write_file(core, "so", FALSE);
	rom_dirs[0] = roms;
	rom_dirs[1] = NULL;
	core_dirs[0] = cores;
	core_dirs[1] = NULL;
	systems[0] = "msx [rom,dsk] = openmsx -cart {rom}";
	systems[1] = NULL;
	g_assert_true(launch_config_set_string_list(f->config, "emulation.rom_dirs", rom_dirs, &error));
	g_assert_true(launch_config_set_string_list(f->config, "emulation.cores_dirs", core_dirs, &error));
	g_assert_true(launch_config_set_string_list(f->config, "emulation.systems", systems, &error));
	g_assert_no_error(error);

	title = launch_emulator_title_from_filename("Chrono_Trigger (USA) [!].sfc");
	g_assert_cmpstr(title, ==, "Chrono Trigger");

	g_assert_cmpuint(scan(f, LAUNCH_PROVIDER_EMULATOR), ==, 3);
	ref = g_strdup_printf("snes:%s", snes_rom);
	chrono = find(f, LAUNCH_PROVIDER_EMULATOR, ref);
	g_assert_cmpstr(launch_item_get_title(chrono), ==, "Chrono Trigger");
	g_assert_cmpint(launch_item_get_kind(chrono), ==, LAUNCH_ITEM_KIND_ROM);
	art = launch_library_get_artwork(f->library, launch_item_get_id(chrono), LAUNCH_ARTWORK_COVER);
	g_assert_nonnull(art);

	/* the preset: RetroArch with the core found in cores_dirs; the ROM stays one argument */
	line = command_line(f, chrono);
	expected = g_strdup_printf("retroarch -L %s '%s'", core, snes_rom);
	g_assert_cmpstr(line, ==, expected);

	/* an added system with its own extensions */
	msx_ref = g_strdup_printf("msx:%s", msx_rom);
	msx_line = command_line(f, find(f, LAUNCH_PROVIDER_EMULATOR, msx_ref));
	g_assert_true(g_str_has_prefix(msx_line, "openmsx -cart "));

	/* a core that is not installed is named */
	{
		g_autofree gchar *gba_ref = g_strdup_printf("gba:%s", nested);

		fusion = find(f, LAUNCH_PROVIDER_EMULATOR, gba_ref);
		missing = launch_service_build_command(f->service, fusion, NULL, &error);
		g_assert_null(missing);
		g_assert_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NOT_FOUND);
		g_assert_nonnull(strstr(error->message, "mgba"));
	}
}

/* -- runners --------------------------------------------------------------- */

static void
test_runners(
	Fixture       *f,
	gconstpointer  data
){
	g_autoptr(GError) error = NULL;
	g_autofree gchar *runner_dir = in_dir(f, "runners");
	g_autofree gchar *steam_root = in_dir(f, "nosteam");
	g_autofree gchar *prefixes = in_dir(f, "prefixes");
	g_autofree gchar *exe = in_dir(f, "Games/Old Game/game.exe");
	g_autofree gchar *wine = in_dir(f, "runners/wine-ge-8/bin/wine");
	g_autofree gchar *proton = in_dir(f, "runners/GE-Proton9-20/proton");
	g_autoptr(LaunchItem) item = NULL;
	g_autoptr(LaunchProfile) profile = NULL;
	g_autoptr(LaunchCommand) command = NULL;
	g_autoptr(GPtrArray) runners = NULL;
	g_autofree gchar *prefix = NULL;
	g_autofree gchar *line = NULL;
	const gchar *dirs[2];
	gboolean saw_wine;
	gboolean saw_proton;
	guint i;

	(void)data;
	write_file(exe, "MZ", FALSE);
	write_file(wine, "#!/bin/sh\nexit 0\n", TRUE);
	write_file(proton, "#!/bin/sh\nexit 0\n", TRUE);
	g_assert_cmpint(g_mkdir_with_parents(steam_root, 0700), ==, 0);
	dirs[0] = runner_dir;
	dirs[1] = NULL;
	g_assert_true(launch_config_set_string_list(f->config, "providers.wine.runner_dirs", dirs, &error));
	g_assert_true(launch_config_set_string(f->config, "providers.wine.prefixes", prefixes, &error));
	g_assert_true(launch_config_set_string(f->config, "providers.steam.root", steam_root, &error));
	g_assert_true(launch_config_set_string(f->config, "providers.wine.default_runner", "wine:wine-ge-8", &error));
	g_assert_no_error(error);

	runners = launch_runner_list(f->config);
	saw_wine = FALSE;
	saw_proton = FALSE;
	for (i = 0; i < runners->len; i++)
	{
		LaunchRunner *runner = g_ptr_array_index(runners, i);

		saw_wine = saw_wine || g_strcmp0(runner->id, "wine:wine-ge-8") == 0;
		saw_proton = saw_proton || (g_strcmp0(runner->id, "proton:GE-Proton9-20") == 0 &&
		                            runner->kind == LAUNCH_RUNNER_PROTON);
	}
	g_assert_true(saw_wine);
	g_assert_true(saw_proton);

	/* a Windows item uses the default runner, its own prefix and its directory */
	item = launch_item_new("Old Game", LAUNCH_ITEM_KIND_GAME, LAUNCH_PROVIDER_WINE, exe);
	g_assert_true(launch_library_add_item(f->library, item, NULL, &error));
	command = launch_service_build_command(f->service, item, NULL, &error);
	g_assert_no_error(error);
	prefix = launch_runner_get_prefix(f->config, item);
	g_assert_cmpstr(launch_command_get_program(command), ==, wine);
	g_assert_cmpstr(launch_command_get_env(command, "WINEPREFIX"), ==, prefix);
	g_assert_true(g_file_test(prefix, G_FILE_TEST_IS_DIR));
	g_assert_true(g_str_has_suffix(launch_command_get_cwd(command), "Old Game"));
	g_clear_pointer(&command, launch_command_unref);

	/* a profile picks Proton: `proton run`, the compat data in the prefix */
	profile = launch_library_get_default_profile(f->library, launch_item_get_id(item));
	launch_profile_set_runner(profile, "proton:GE-Proton9-20");
	command = launch_service_build_command(f->service, item, profile, &error);
	g_assert_no_error(error);
	line = launch_command_to_string(command);
	g_assert_cmpstr(launch_command_get_env(command, "STEAM_COMPAT_DATA_PATH"), ==, prefix);
	g_assert_cmpstr(launch_command_get_env(command, "STEAM_COMPAT_CLIENT_INSTALL_PATH"), ==, steam_root);
	g_assert_cmpstr(launch_command_get_program(command), ==, proton);
	g_assert_nonnull(strstr(line, " run '"));

	/* "proton" alone is the newest found */
	g_clear_pointer(&command, launch_command_unref);
	launch_profile_set_runner(profile, "proton");
	command = launch_service_build_command(f->service, item, profile, &error);
	g_assert_no_error(error);
	g_assert_cmpstr(launch_command_get_program(command), ==, proton);
}

/* -- source builds --------------------------------------------------------- */

typedef struct
{
	GMainLoop *loop;
	gboolean   ok;
	gchar     *log;
	GError    *error;
} BuildWait;

static void
on_built(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	BuildWait *wait = user_data;

	(void)source;
	wait->ok = launch_source_build_finish(result, &wait->log, &wait->error);
	g_main_loop_quit(wait->loop);
}

static void
test_source(
	Fixture       *f,
	gconstpointer  data
){
	g_autoptr(GError) error = NULL;
	g_autofree gchar *src = in_dir(f, "src/hello");
	g_autofree gchar *makefile = in_dir(f, "src/hello/Makefile");
	g_autofree gchar *builds = in_dir(f, "builds");
	g_autofree gchar *make = g_find_program_in_path("make");
	g_autoptr(LaunchItem) item = NULL;
	g_autoptr(LaunchProfile) profile = NULL;
	g_autoptr(LaunchCommand) unbuilt = NULL;
	g_autoptr(LaunchCommand) command = NULL;
	g_autofree gchar *binary = NULL;
	BuildWait wait;

	(void)data;
	if (make == NULL)
	{
		g_test_skip("make is not installed");
		return;
	}
	/* a "build" that writes a script, with an option from the profile */
	write_file(makefile, "GREETING ?= hi\nall:\n\tprintf '#!/bin/sh\\necho $(GREETING)\\n' > hello\n\tchmod +x hello\n",
	           FALSE);
	g_assert_true(launch_config_set_string(f->config, "providers.source.build_dir", builds, &error));
	item = launch_item_new("Hello", LAUNCH_ITEM_KIND_APP, LAUNCH_PROVIDER_SOURCE, src);
	g_assert_true(launch_library_add_item(f->library, item, NULL, &error));
	profile = launch_library_get_default_profile(f->library, launch_item_get_id(item));

	/* no binary named: a configuration error */
	unbuilt = launch_service_build_command(f->service, item, profile, &error);
	g_assert_null(unbuilt);
	g_assert_error(error, LAUNCH_ERROR, LAUNCH_ERROR_CONFIG);
	g_clear_error(&error);

	launch_profile_set_provider_data(profile, "binary=hello \"options=GREETING=hello\"");
	g_assert_true(launch_library_save_profile(f->library, launch_item_get_id(item), profile, &error));
	g_assert_no_error(error);

	/* not built yet: says how */
	unbuilt = launch_service_build_command(f->service, item, profile, &error);
	g_assert_null(unbuilt);
	g_assert_error(error, LAUNCH_ERROR, LAUNCH_ERROR_PROVIDER);
	g_assert_nonnull(strstr(error->message, "librelaunch build"));
	g_clear_error(&error);

	memset(&wait, 0, sizeof(wait));
	wait.loop = f->loop;
	launch_source_build_async(f->config, item, profile, FALSE, NULL, on_built, &wait);
	g_main_loop_run(f->loop);
	g_assert_no_error(wait.error);
	g_assert_true(wait.ok);
	g_assert_true(g_file_test(wait.log, G_FILE_TEST_IS_REGULAR));
	g_free(wait.log);

	command = launch_service_build_command(f->service, item, profile, &error);
	g_assert_no_error(error);
	binary = g_build_filename(src, "hello", NULL);
	g_assert_cmpstr(launch_command_get_program(command), ==, binary);
	g_assert_cmpstr(launch_command_get_cwd(command), ==, src);
	{
		g_autofree gchar *script = NULL;

		g_assert_true(g_file_get_contents(binary, &script, NULL, NULL));
		g_assert_nonnull(strstr(script, "echo hello"));
	}
}

/* -- external tracking ----------------------------------------------------- */

static void
test_process_find(
	void
){
	g_autoptr(GSubprocess) child = NULL;
	g_autoptr(GError) error = NULL;
	g_autoptr(GArray) found = NULL;
	g_autoptr(GArray) none = NULL;
	g_autofree gchar *marker = g_strdup_printf("AppId=%u", g_random_int());

	/* $0 of sh -c carries the marker into the command line (a second
	 * command keeps the shell from exec-ing sleep and losing it) */
	child = g_subprocess_new(G_SUBPROCESS_FLAGS_NONE, &error, "/bin/sh", "-c", "sleep 30; true", marker, NULL);
	g_assert_no_error(error);
	g_usleep(100000);
	found = launch_process_find(marker);
	g_assert_cmpuint(found->len, ==, 1);
	g_assert_cmpint(g_array_index(found, gint, 0), ==, atoi(g_subprocess_get_identifier(child)));
	g_assert_cmpuint(launch_process_signal_all(found, SIGTERM), ==, 1);
	g_assert_true(g_subprocess_wait(child, NULL, &error));
	none = launch_process_find(marker);
	g_assert_cmpuint(none->len, ==, 0);
}

/* a provider whose launcher starts the program in the background and
 * exits at once, as `steam -applaunch` does when Steam runs */
#define TEST_TYPE_HANDOFF_PROVIDER (test_handoff_provider_get_type ())
G_DECLARE_FINAL_TYPE(TestHandoffProvider, test_handoff_provider, TEST, HANDOFF_PROVIDER, LaunchProvider)

struct _TestHandoffProvider
{
	LaunchProvider parent_instance;
};

G_DEFINE_FINAL_TYPE(TestHandoffProvider, test_handoff_provider, LAUNCH_TYPE_PROVIDER)

static const gchar *
handoff_get_id(
	LaunchProvider *self
){
	(void)self;
	return "handoff";
}

static LaunchCommand *
handoff_build_command(
	LaunchProvider  *self,
	LaunchItem      *item,
	LaunchProfile   *profile,
	GError         **error
){
	g_autofree gchar *script = NULL;
	const gchar *argv[4];

	(void)self;
	(void)profile;
	(void)error;
	/* the "game" runs 3 s with the marker in its command line; the launcher exits now */
	script = g_strdup_printf("/bin/sh -c 'sleep 3; true' %s >/dev/null 2>&1 &", launch_item_get_provider_ref(item));
	argv[0] = "/bin/sh";
	argv[1] = "-c";
	argv[2] = script;
	argv[3] = NULL;
	return launch_command_new(argv);
}

static gchar *
handoff_get_external_match(
	LaunchProvider *self,
	LaunchItem     *item
){
	(void)self;
	return g_strdup(launch_item_get_provider_ref(item));
}

static void
test_handoff_provider_class_init(
	TestHandoffProviderClass *klass
){
	LaunchProviderClass *provider_class = LAUNCH_PROVIDER_CLASS(klass);

	provider_class->get_id = handoff_get_id;
	provider_class->build_command = handoff_build_command;
	provider_class->get_external_match = handoff_get_external_match;
}

static void
test_handoff_provider_init(
	TestHandoffProvider *self
){
	(void)self;
}

static void
on_session_ended(
	LaunchService *service,
	LaunchSession *session,
	gpointer       user_data
){
	Fixture *f = user_data;

	(void)service;
	(void)session;
	g_main_loop_quit(f->loop);
}

static void
test_external_tracking(
	Fixture       *f,
	gconstpointer  data
){
	g_autoptr(GError) error = NULL;
	g_autoptr(LaunchProvider) provider = g_object_new(TEST_TYPE_HANDOFF_PROVIDER, NULL);
	g_autoptr(LaunchItem) item = NULL;
	g_autofree gchar *marker = g_strdup_printf("LaunchTestMarker%u", g_random_int());
	LaunchSession *session;
	gint64 started;

	(void)data;
	g_assert_true(launch_provider_registry_register(launch_service_get_providers(f->service), provider, &error));
	item = launch_item_new("Handed Off", LAUNCH_ITEM_KIND_GAME, "handoff", marker);
	g_assert_true(launch_library_add_item(f->library, item, NULL, &error));
	g_signal_connect(f->service, "session-ended", G_CALLBACK(on_session_ended), f);

	started = g_get_monotonic_time();
	session = launch_service_launch(f->service, item, NULL, &error);
	g_assert_no_error(error);
	g_object_ref(session);
	g_main_loop_run(f->loop);

	/* the session lasted as long as the program, not the instant launcher */
	g_assert_cmpint(g_get_monotonic_time() - started, >=, 2 * G_USEC_PER_SEC);
	g_assert_cmpint(launch_session_get_state(session), ==, LAUNCH_SESSION_EXITED);
	g_assert_cmpint(launch_session_get_exit_status(session), ==, 0);
	g_object_unref(session);
}

/* -- duplicates ------------------------------------------------------------ */

/* "DOOM" from Steam and from Lutris is one item with a Lutris profile */
static void
test_merge_duplicates(
	Fixture       *f,
	gconstpointer  data
){
	g_autoptr(GError) error = NULL;
	g_autofree gchar *root = in_dir(f, "steam");
	g_autofree gchar *vdf_path = g_build_filename(root, "steamapps", "libraryfolders.vdf", NULL);
	g_autofree gchar *folders = NULL;
	g_autofree gchar *db_path = in_dir(f, "lutris/pga.db");
	g_autofree gchar *line = NULL;
	g_autofree gchar *steam_line = NULL;
	g_autofree gchar *normalized = NULL;
	g_autoptr(LaunchProfile) lutris = NULL;
	g_autoptr(GListModel) profiles = NULL;
	LaunchItem *doom;
	sqlite3 *db;

	(void)data;
	normalized = launch_library_normalize_title("DOOM: Eternal™ (2020)");
	g_assert_cmpstr(normalized, ==, "doometernal2020");

	folders = g_strdup_printf("\"libraryfolders\"\n{\n\t\"0\"\n\t{\n\t\t\"path\"\t\t\"%s\"\n\t}\n}\n", root);
	write_file(vdf_path, folders, FALSE);
	write_manifest(root, "2280", "DOOM", "4");
	g_assert_true(launch_config_set_string(f->config, "providers.steam.root", root, &error));
	{
		g_autofree gchar *lutris_dir = in_dir(f, "lutris");

		g_assert_cmpint(g_mkdir_with_parents(lutris_dir, 0700), ==, 0);
	}
	g_assert_cmpint(sqlite3_open(db_path, &db), ==, SQLITE_OK);
	g_assert_cmpint(sqlite3_exec(db,
	                             "CREATE TABLE games (id INTEGER PRIMARY KEY, name TEXT, sortname TEXT, slug TEXT, "
	                             "runner TEXT, directory TEXT, installed INTEGER);"
	                             "INSERT INTO games VALUES (7, 'Doom', 'doom', 'doom', 'wine', '/games/doom', 1);"
	                             "INSERT INTO games VALUES (9, 'Quake', 'quake', 'quake', 'linux', '/q', 1);",
	                             NULL, NULL, NULL), ==, SQLITE_OK);
	sqlite3_close(db);
	g_assert_true(launch_config_set_string(f->config, "providers.lutris.database", db_path, &error));
	g_assert_no_error(error);
	launch_library_set_merge_duplicates(f->library, TRUE);

	g_assert_cmpuint(scan(f, LAUNCH_PROVIDER_STEAM), ==, 1);
	/* Quake is new; Doom folds into the Steam item */
	g_assert_cmpuint(scan(f, LAUNCH_PROVIDER_LUTRIS), ==, 1);
	doom = find(f, LAUNCH_PROVIDER_STEAM, "2280");
	g_assert_true(find(f, LAUNCH_PROVIDER_LUTRIS, "7") == doom);
	g_assert_cmpstr(launch_item_get_provider(doom), ==, LAUNCH_PROVIDER_STEAM);

	/* the Lutris copy is a profile that launches through Lutris */
	lutris = launch_library_find_profile(f->library, launch_item_get_id(doom), "Lutris", &error);
	g_assert_no_error(error);
	g_assert_nonnull(lutris);
	{
		g_autoptr(LaunchCommand) command = launch_service_build_command(f->service, doom, lutris, &error);

		g_assert_no_error(error);
		line = launch_command_to_string(command);
	}
	g_assert_cmpstr(line, ==, "lutris lutris:rungameid/7");
	steam_line = command_line(f, doom);
	g_assert_nonnull(strstr(steam_line, "2280"));
	g_assert_null(strstr(steam_line, "lutris"));

	/* a rescan folds into the same profile, never a second one */
	g_assert_cmpuint(scan(f, LAUNCH_PROVIDER_LUTRIS), ==, 0);
	profiles = launch_library_list_profiles(f->library, launch_item_get_id(doom));
	g_assert_cmpuint(g_list_model_get_n_items(profiles), ==, 2);

	/* the alias survives a reopen */
	{
		g_autofree gchar *path = in_dir(f, "library.db");
		g_autoptr(LaunchLibrary) again = launch_library_open(path, &error);

		g_assert_no_error(error);
		g_assert_nonnull(launch_library_find_item(again, LAUNCH_PROVIDER_LUTRIS, "7"));
	}
}

/* -- library.watch --------------------------------------------------------- */

static void
on_watch_item_added(
	LaunchLibrary *library,
	LaunchItem    *item,
	gpointer       user_data
){
	Fixture *f = user_data;

	(void)library;
	(void)item;
	g_main_loop_quit(f->loop);
}

static gboolean
on_watch_timeout(
	gpointer user_data
){
	g_main_loop_quit(user_data);
	return G_SOURCE_REMOVE;
}

/* a ROM copied into a watched folder appears on its own */
static void
test_watch(
	Fixture       *f,
	gconstpointer  data
){
	g_autoptr(GError) error = NULL;
	g_autofree gchar *roms = in_dir(f, "ROMs");
	g_autofree gchar *first = in_dir(f, "ROMs/nes/Contra (USA).nes");
	g_autofree gchar *second = in_dir(f, "ROMs/nes/Metroid (USA).nes");
	g_autofree gchar *ref = NULL;
	const gchar *rom_dirs[2];
	guint timeout;

	(void)data;
	write_file(first, "rom", FALSE);
	rom_dirs[0] = roms;
	rom_dirs[1] = NULL;
	g_assert_true(launch_config_set_string_list(f->config, "emulation.rom_dirs", rom_dirs, &error));
	g_assert_no_error(error);
	g_assert_cmpuint(scan(f, LAUNCH_PROVIDER_EMULATOR), ==, 1);

	launch_service_set_watching(f->service, TRUE);
	g_assert_true(launch_service_get_watching(f->service));
	g_signal_connect(f->library, "item-added", G_CALLBACK(on_watch_item_added), f);
	write_file(second, "rom", FALSE);
	timeout = g_timeout_add_seconds(20, on_watch_timeout, f->loop);
	g_main_loop_run(f->loop);
	g_source_remove(timeout);
	g_signal_handlers_disconnect_by_data(f->library, f);

	ref = g_strdup_printf("nes:%s", second);
	g_assert_nonnull(launch_library_find_item(f->library, LAUNCH_PROVIDER_EMULATOR, ref));
	launch_service_set_watching(f->service, FALSE);
	g_assert_false(launch_service_get_watching(f->service));
}

/* -- desktop export -------------------------------------------------------- */

static void
test_desktop_export(
	Fixture       *f,
	gconstpointer  data
){
	g_autoptr(GError) error = NULL;
	g_autoptr(LaunchItem) item = NULL;
	g_autoptr(GKeyFile) entry = g_key_file_new();
	g_autofree gchar *path = NULL;
	g_autofree gchar *name = NULL;
	g_autofree gchar *exec = NULL;
	g_autofree gchar *icon = NULL;
	g_autofree gchar *categories = NULL;

	(void)data;
	item = launch_item_new("Celeste", LAUNCH_ITEM_KIND_GAME, LAUNCH_PROVIDER_PATH, "/games/celeste/Celeste");
	launch_item_set_icon(item, "celeste");
	launch_item_set_description(item, "Climb the mountain.\nSecond line.");
	g_assert_true(launch_service_add_item(f->service, item, &error));
	g_assert_no_error(error);

	path = launch_desktop_entry_export(f->library, item, &error);
	g_assert_no_error(error);
	g_assert_true(g_str_has_prefix(path, g_get_user_data_dir()));
	g_assert_true(g_key_file_load_from_file(entry, path, G_KEY_FILE_NONE, &error));
	name = g_key_file_get_string(entry, "Desktop Entry", "Name", NULL);
	exec = g_key_file_get_string(entry, "Desktop Entry", "Exec", NULL);
	icon = g_key_file_get_string(entry, "Desktop Entry", "Icon", NULL);
	categories = g_key_file_get_string(entry, "Desktop Entry", "Categories", NULL);
	g_assert_cmpstr(name, ==, "Celeste");
	g_assert_nonnull(strstr(exec, launch_item_get_id(item)));
	g_assert_true(g_str_has_suffix(exec, "--detach"));
	g_assert_cmpstr(icon, ==, "celeste");
	g_assert_cmpstr(categories, ==, "Game;");
	{
		g_autofree gchar *comment = g_key_file_get_string(entry, "Desktop Entry", "Comment", NULL);

		g_assert_cmpstr(comment, ==, "Climb the mountain.");
	}

	g_assert_true(launch_desktop_entry_remove(launch_item_get_id(item), &error));
	g_assert_false(g_file_test(path, G_FILE_TEST_EXISTS));
	/* removing what is not there is fine */
	g_assert_true(launch_desktop_entry_remove(launch_item_get_id(item), &error));
	g_assert_no_error(error);
}

/* -- Heroic ---------------------------------------------------------------- */

static void
test_heroic(
	Fixture       *f,
	gconstpointer  data
){
	g_autoptr(GError) error = NULL;
	g_autofree gchar *root = in_dir(f, "heroic");
	g_autofree gchar *epic = in_dir(f, "heroic/legendaryConfig/legendary/installed.json");
	g_autofree gchar *gog = in_dir(f, "heroic/gog_store/installed.json");
	g_autofree gchar *gog_titles = in_dir(f, "heroic/store_cache/gog_library.json");
	g_autofree gchar *nile = in_dir(f, "heroic/nile_config/nile/installed.json");
	g_autofree gchar *nile_titles = in_dir(f, "heroic/store_cache/nile_library.json");
	g_autofree gchar *line = NULL;
	g_autofree gchar *match = NULL;
	LaunchProvider *provider;
	LaunchItem *quail;

	(void)data;
	write_file(epic,
	           "{\"Quail\": {\"app_name\": \"Quail\", \"title\": \"Quail Quest\", \"install_path\": \"/games/Quail\","
	           " \"is_dlc\": false},"
	           " \"QuailDLC\": {\"title\": \"Quail Quest: Extra Feathers\", \"install_path\": \"/games/Quail\","
	           " \"is_dlc\": true}}", FALSE);
	write_file(gog, "{\"installed\": [{\"appName\": \"1207658924\", \"platform\": \"linux\","
	                " \"install_path\": \"/games/Lost Valley\", \"is_dlc\": false}]}", FALSE);
	write_file(gog_titles, "{\"games\": [{\"app_name\": \"1207658924\", \"title\": \"Lost Valley\"}]}", FALSE);
	write_file(nile, "[{\"id\": \"amzn1.adg.product.42\", \"path\": \"/games/Prime Rush\"}]", FALSE);
	write_file(nile_titles, "{\"library\": []}", FALSE);
	g_assert_true(launch_config_set_string(f->config, "providers.heroic.root", root, &error));
	g_assert_no_error(error);

	/* the DLC is left out; an Amazon game without a cached title takes its folder name */
	g_assert_cmpuint(scan(f, LAUNCH_PROVIDER_HEROIC), ==, 3);
	quail = find(f, LAUNCH_PROVIDER_HEROIC, "legendary:Quail");
	g_assert_cmpstr(launch_item_get_title(quail), ==, "Quail Quest");
	g_assert_cmpstr(launch_item_get_title(find(f, LAUNCH_PROVIDER_HEROIC, "gog:1207658924")), ==, "Lost Valley");
	g_assert_cmpstr(launch_item_get_title(find(f, LAUNCH_PROVIDER_HEROIC, "nile:amzn1.adg.product.42")), ==,
	                "Prime Rush");
	g_assert_null(launch_library_find_item(f->library, LAUNCH_PROVIDER_HEROIC, "legendary:QuailDLC"));

	line = command_line(f, quail);
	g_assert_cmpstr(line, ==, "heroic --no-gui 'heroic://launch?appName=Quail&runner=legendary'");
	provider = launch_provider_registry_lookup(launch_service_get_providers(f->service), LAUNCH_PROVIDER_HEROIC);
	match = launch_provider_get_external_match(provider, quail);
	g_assert_cmpstr(match, ==, "/games/Quail");
	g_assert_cmpuint(scan(f, LAUNCH_PROVIDER_HEROIC), ==, 0);
}

/* -- itch.io --------------------------------------------------------------- */

static void
test_itch(
	Fixture       *f,
	gconstpointer  data
){
	g_autoptr(GError) error = NULL;
	g_autofree gchar *db_path = in_dir(f, "itch/db/butler.db");
	g_autofree gchar *apps = in_dir(f, "itch/apps");
	g_autofree gchar *native = in_dir(f, "itch/apps/cozy-farm/CozyFarm.x86_64");
	g_autofree gchar *windows = in_dir(f, "itch/apps/dungeon/Dungeon.exe");
	g_autofree gchar *wine = in_dir(f, "runners/wine-ge-8/bin/wine");
	g_autofree gchar *runner_dir = in_dir(f, "runners");
	g_autofree gchar *prefixes = in_dir(f, "prefixes");
	g_autofree gchar *sql = NULL;
	g_autoptr(LaunchCommand) command = NULL;
	const gchar *dirs[2];
	LaunchItem *farm;
	LaunchItem *dungeon;
	sqlite3 *db;

	(void)data;
	write_file(native, "#!/bin/sh\n", TRUE);
	write_file(windows, "MZ", FALSE);
	write_file(wine, "#!/bin/sh\nexit 0\n", TRUE);
	{
		g_autofree gchar *dir = in_dir(f, "itch/db");

		g_assert_cmpint(g_mkdir_with_parents(dir, 0700), ==, 0);
	}
	g_assert_cmpint(sqlite3_open(db_path, &db), ==, SQLITE_OK);
	sql = g_strdup_printf(
		"CREATE TABLE games (id INTEGER PRIMARY KEY, title TEXT, classification TEXT, short_text TEXT);"
		"CREATE TABLE install_locations (id TEXT PRIMARY KEY, path TEXT);"
		"CREATE TABLE caves (id TEXT PRIMARY KEY, game_id INTEGER, verdict TEXT, install_location_id TEXT,"
		"  install_folder_name TEXT, custom_install_folder TEXT);"
		"INSERT INTO install_locations VALUES ('loc1', '%s');"
		"INSERT INTO games VALUES (1, 'Cozy Farm', 'game', 'Grow turnips.');"
		"INSERT INTO games VALUES (2, 'Dungeon Delve', 'game', '');"
		"INSERT INTO games VALUES (3, 'Pixel Pack', 'assets', '');"
		"INSERT INTO caves VALUES ('cave-a', 1, '{\"basePath\": \"%s/cozy-farm\", \"candidates\": ["
		"  {\"path\": \"CozyFarm.exe\", \"flavor\": \"windows\"}, {\"path\": \"CozyFarm.x86_64\", \"flavor\": \"linux\"}]}',"
		"  'loc1', 'cozy-farm', NULL);"
		"INSERT INTO caves VALUES ('cave-b', 2, '{\"candidates\": [{\"path\": \"Dungeon.exe\", \"flavor\": \"windows\"}]}',"
		"  'loc1', 'dungeon', NULL);"
		"INSERT INTO caves VALUES ('cave-c', 3, '{}', 'loc1', 'pack', NULL);", apps, apps);
	g_assert_cmpint(sqlite3_exec(db, sql, NULL, NULL, NULL), ==, SQLITE_OK);
	sqlite3_close(db);
	g_assert_true(launch_config_set_string(f->config, "providers.itch.database", db_path, &error));
	dirs[0] = runner_dir;
	dirs[1] = NULL;
	g_assert_true(launch_config_set_string_list(f->config, "providers.wine.runner_dirs", dirs, &error));
	g_assert_true(launch_config_set_string(f->config, "providers.wine.prefixes", prefixes, &error));
	g_assert_true(launch_config_set_string(f->config, "providers.wine.default_runner", "wine:wine-ge-8", &error));
	g_assert_no_error(error);

	/* assets are not launchable */
	g_assert_cmpuint(scan(f, LAUNCH_PROVIDER_ITCH), ==, 2);
	g_assert_null(launch_library_find_item(f->library, LAUNCH_PROVIDER_ITCH, "cave-c"));
	farm = find(f, LAUNCH_PROVIDER_ITCH, "cave-a");
	g_assert_cmpstr(launch_item_get_description(farm), ==, "Grow turnips.");

	/* the native build wins over the .exe, run in its folder */
	command = launch_service_build_command(f->service, farm, NULL, &error);
	g_assert_no_error(error);
	g_assert_cmpstr(launch_command_get_program(command), ==, native);
	g_assert_true(g_str_has_suffix(launch_command_get_cwd(command), "cozy-farm"));
	g_clear_pointer(&command, launch_command_unref);

	/* a Windows-only game: the folder from the install location, the default Wine runner */
	dungeon = find(f, LAUNCH_PROVIDER_ITCH, "cave-b");
	command = launch_service_build_command(f->service, dungeon, NULL, &error);
	g_assert_no_error(error);
	g_assert_cmpstr(launch_command_get_program(command), ==, wine);
	g_assert_nonnull(launch_command_get_env(command, "WINEPREFIX"));
}

/* -- Bottles --------------------------------------------------------------- */

static void
test_bottles(
	Fixture       *f,
	gconstpointer  data
){
	g_autoptr(GError) error = NULL;
	g_autofree gchar *root = in_dir(f, "bottles");
	g_autofree gchar *gaming = in_dir(f, "bottles/Gaming/bottle.yml");
	g_autofree gchar *office = in_dir(f, "bottles/Office/bottle.yml");
	g_autofree gchar *line = NULL;
	g_autofree gchar *match = NULL;
	LaunchProvider *provider;
	LaunchItem *game;

	(void)data;
	write_file(gaming,
	           "Name: My Games\n"
	           "Runner: soda-7.0-9\n"
	           "External_Programs:\n"
	           "  8b0c-1:\n"
	           "    id: 8b0c-1\n"
	           "    name: Old Racer\n"
	           "    executable: Racer.exe\n"
	           "    path: /games/Racer/Racer.exe\n"
	           "  8b0c-2:\n"
	           "    name: Gone Game\n"
	           "    path: /games/Gone/Gone.exe\n"
	           "    removed: true\n", FALSE);
	write_file(office, "Name: Office\nExternal_Programs: {}\n", FALSE);
	g_assert_true(launch_config_set_string(f->config, "providers.bottles.root", root, &error));
	g_assert_no_error(error);

	g_assert_cmpuint(scan(f, LAUNCH_PROVIDER_BOTTLES), ==, 1);
	game = find(f, LAUNCH_PROVIDER_BOTTLES, "Gaming:8b0c-1");
	g_assert_cmpstr(launch_item_get_title(game), ==, "Old Racer");
	line = command_line(f, game);
	g_assert_cmpstr(line, ==, "bottles-cli run -b 'My Games' -p 'Old Racer'");
	provider = launch_provider_registry_lookup(launch_service_get_providers(f->service), LAUNCH_PROVIDER_BOTTLES);
	match = launch_provider_get_external_match(provider, game);
	g_assert_cmpstr(match, ==, "Racer.exe");
}

int
main(
	int    argc,
	char **argv
){
	g_test_init(&argc, &argv, NULL);
	g_test_add_func("/importers/vdf", test_vdf);
	g_test_add_func("/importers/process-find", test_process_find);
#define ADD(path, func) g_test_add(path, Fixture, NULL, fixture_setup, func, fixture_teardown)
	ADD("/importers/steam", test_steam);
	ADD("/importers/lutris", test_lutris);
	ADD("/importers/emulator", test_emulator);
	ADD("/importers/runners", test_runners);
	ADD("/importers/source", test_source);
	ADD("/importers/external-tracking", test_external_tracking);
	ADD("/importers/merge-duplicates", test_merge_duplicates);
	ADD("/importers/watch", test_watch);
	ADD("/importers/desktop-export", test_desktop_export);
	ADD("/importers/heroic", test_heroic);
	ADD("/importers/itch", test_itch);
	ADD("/importers/bottles", test_bottles);
#undef ADD
	return g_test_run();
}
