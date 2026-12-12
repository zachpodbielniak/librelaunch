/* test-saves.c - save-game backup and restore
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Everything runs in a scratch directory: a fake Steam library with a
 * Proton prefix, a small Ludusavi manifest, native save folders under the
 * (private) home, and a libsoup server on its own thread standing in for
 * the manifest download.  Nothing leaves the machine.
 */

#include <string.h>
#include <sys/stat.h>
#include <archive.h>
#include <archive_entry.h>
#include <glib/gstdio.h>
#include <libsoup/soup.h>

#include "launch-test-util.h"
#include "saves/launch-saves-private.h"

/* the manifest: a Steam game by id, a native game by title, and a decoy */
static const gchar manifest_text[] =
	"\"Quail Quest\":\n"
	"  files:\n"
	"    \"<winAppData>/QuailStudio/Quail\":\n"
	"      tags: [save]\n"
	"      when:\n"
	"        - os: windows\n"
	"    \"<winLocalAppData>/QuailStudio/settings.ini\":\n"
	"      tags: [config]\n"
	"      when:\n"
	"        - os: windows\n"
	"    \"<base>/userdata/*.sav\":\n"
	"      tags: [save]\n"
	"  installDir:\n"
	"    QuailQuest: {}\n"
	"  steam:\n"
	"    id: 4242\n"
	"\"Tide Runner: Deluxe!\":\n"
	"  files:\n"
	"    \"<xdgData>/tiderunner/saves\":\n"
	"      tags: [save]\n"
	"      when:\n"
	"        - os: linux\n"
	"    \"<home>/.tiderunner/**/*.dat\":\n"
	"      tags: [save]\n"
	"      when:\n"
	"        - os: linux\n"
	"\"Decoy\":\n"
	"  files:\n"
	"    \"<home>/.decoy\":\n"
	"      tags: [save]\n"
	"  steam:\n"
	"    id: 99\n";

typedef struct
{
	gchar         *dir;
	gchar         *manifest;
	gchar         *steam;
	gchar         *prefix;
	LaunchConfig  *config;
	LaunchLibrary *library;
	LaunchService *service;
	LaunchSaves   *saves;
	LaunchItem    *quail;    /* Steam, Proton prefix */
	LaunchItem    *tide;     /* native, by title */
	GMainLoop     *loop;
} Fixture;

static void
write_file(
	const gchar *path,
	const gchar *contents
){
	g_autofree gchar *dir = g_path_get_dirname(path);

	g_assert_cmpint(g_mkdir_with_parents(dir, 0700), ==, 0);
	g_assert_true(g_file_set_contents(path, contents, -1, NULL));
}

static gchar *
read_file(
	const gchar *path
){
	gchar *text = NULL;

	g_assert_true(g_file_get_contents(path, &text, NULL, NULL));
	return text;
}

static gchar *
in_dir(
	Fixture     *f,
	const gchar *relative
){
	return g_build_filename(f->dir, relative, NULL);
}

static gchar *
in_home(
	const gchar *relative
){
	return g_build_filename(g_get_home_dir(), relative, NULL);
}

/* the save files of both games, with @tag in their contents */
static void
write_saves(
	Fixture     *f,
	const gchar *tag
){
	g_autofree gchar *slot = g_build_filename(f->prefix, "drive_c/users/steamuser/AppData/Roaming/QuailStudio/Quail/slot1.sav",
	                                          NULL);
	g_autofree gchar *settings = g_build_filename(f->prefix, "drive_c/users/steamuser/AppData/Local/QuailStudio/settings.ini",
	                                              NULL);
	g_autofree gchar *userdata = g_build_filename(f->steam, "steamapps/common/QuailQuest/userdata/profile.sav", NULL);
	g_autofree gchar *tide_save = in_home(".local/share/tiderunner/saves/run.json");
	g_autofree gchar *tide_dat = in_home(".tiderunner/deep/er/best.dat");
	g_autofree gchar *slot_text = g_strdup_printf("quail slot %s", tag);
	g_autofree gchar *tide_text = g_strdup_printf("tide run %s", tag);

	write_file(slot, slot_text);
	write_file(settings, "volume=7");
	write_file(userdata, "profile");
	write_file(tide_save, tide_text);
	write_file(tide_dat, "best");
}

static void
fixture_setup(
	Fixture       *f,
	gconstpointer  data
){
	g_autoptr(GError) error = NULL;
	g_autofree gchar *db = NULL;
	g_autofree gchar *saves_dir = NULL;
	g_autofree gchar *acf = NULL;
	g_autofree gchar *folders = NULL;
	g_autofree gchar *folders_text = NULL;

	(void)data;
	f->dir = launch_test_tmpdir();
	f->manifest = in_dir(f, "manifest.yaml");
	write_file(f->manifest, manifest_text);

	/* a Steam library with the game installed and a Proton prefix */
	f->steam = in_dir(f, "Steam");
	folders = g_build_filename(f->steam, "steamapps/libraryfolders.vdf", NULL);
	folders_text = g_strdup_printf("\"libraryfolders\"\n{\n\t\"0\"\n\t{\n\t\t\"path\"\t\t\"%s\"\n\t}\n}\n", f->steam);
	write_file(folders, folders_text);
	acf = g_build_filename(f->steam, "steamapps/appmanifest_4242.acf", NULL);
	write_file(acf, "\"AppState\"\n{\n\t\"appid\"\t\t\"4242\"\n\t\"name\"\t\t\"Quail Quest\"\n"
	                "\t\"StateFlags\"\t\t\"4\"\n\t\"installdir\"\t\t\"QuailQuest\"\n}\n");
	f->prefix = g_build_filename(f->steam, "steamapps/compatdata/4242/pfx", NULL);
	{
		g_autofree gchar *users = g_build_filename(f->prefix, "drive_c/users/steamuser", NULL);

		g_assert_cmpint(g_mkdir_with_parents(users, 0700), ==, 0);
	}

	db = in_dir(f, "library.db");
	saves_dir = in_dir(f, "backups");
	f->config = launch_config_new();
	g_assert_true(launch_config_set_string(f->config, "providers.steam.root", f->steam, &error));
	g_assert_true(launch_config_set_string(f->config, "saves.manifest", f->manifest, &error));
	g_assert_true(launch_config_set_string(f->config, "saves.dir", saves_dir, &error));
	g_assert_true(launch_config_set_string(f->config, "saves.auto_backup", "off", &error));
	g_assert_no_error(error);
	f->library = launch_library_open(db, &error);
	g_assert_no_error(error);
	f->service = launch_service_new(f->config, f->library);
	launch_service_set_uses_scopes(f->service, FALSE);
	f->saves = launch_saves_new(f->config, f->library, f->service);
	f->loop = g_main_loop_new(NULL, FALSE);

	f->quail = launch_item_new("Quail Quest (Remastered)", LAUNCH_ITEM_KIND_GAME, LAUNCH_PROVIDER_STEAM, "4242");
	g_assert_true(launch_library_add_item(f->library, f->quail, NULL, &error));
	f->tide = launch_item_new("Tide Runner Deluxe", LAUNCH_ITEM_KIND_GAME, LAUNCH_PROVIDER_PATH, "/bin/true");
	g_assert_true(launch_library_add_item(f->library, f->tide, NULL, &error));
	g_assert_no_error(error);
}

static void
fixture_teardown(
	Fixture       *f,
	gconstpointer  data
){
	(void)data;
	g_clear_object(&f->quail);
	g_clear_object(&f->tide);
	g_clear_object(&f->saves);
	g_clear_object(&f->service);
	g_clear_object(&f->library);
	g_clear_object(&f->config);
	g_main_loop_unref(f->loop);
	/* the private home of the test run goes with its sandbox */
	launch_test_rmdir(f->dir);
	g_free(f->dir);
	g_free(f->manifest);
	g_free(f->steam);
	g_free(f->prefix);
}

/* -- the manifest and paths ----------------------------------------------------- */

static void
test_manifest(
	Fixture       *f,
	gconstpointer  data
){
	g_autoptr(GError) error = NULL;
	g_autoptr(GPtrArray) wanted = g_ptr_array_new_with_free_func(g_free);
	g_autoptr(GPtrArray) games = NULL;
	SaveWanted *w;
	SaveGame *quail;
	SaveGame *tide;
	SaveRule *rule;

	(void)data;
	/* the Steam id wins over a title that does not match */
	w = g_new0(SaveWanted, 1);
	w->title = "Something Else";
	w->steam_id = 4242;
	g_ptr_array_add(wanted, w);
	/* punctuation and case do not matter for titles */
	w = g_new0(SaveWanted, 1);
	w->title = "tide runner deluxe";
	g_ptr_array_add(wanted, w);
	w = g_new0(SaveWanted, 1);
	w->title = "Not In The Manifest";
	g_ptr_array_add(wanted, w);

	games = launch_save_manifest_find(f->manifest, wanted, &error);
	g_assert_no_error(error);
	g_assert_cmpuint(games->len, ==, 3);
	quail = g_ptr_array_index(games, 0);
	tide = g_ptr_array_index(games, 1);
	g_assert_nonnull(quail);
	g_assert_cmpstr(quail->name, ==, "Quail Quest");
	g_assert_cmpint(quail->steam_id, ==, 4242);
	g_assert_cmpuint(quail->rules->len, ==, 3);
	g_assert_cmpstr(quail->install_dirs[0], ==, "QuailQuest");
	rule = g_ptr_array_index(quail->rules, 1);
	g_assert_true(rule->config);
	g_assert_false(rule->save);
	g_assert_cmpuint(rule->os, ==, SAVE_OS_WINDOWS);
	g_assert_nonnull(tide);
	g_assert_cmpstr(tide->name, ==, "Tide Runner: Deluxe!");
	g_assert_null(g_ptr_array_index(games, 2));

	/* not YAML at all */
	{
		g_autofree gchar *bad = in_dir(f, "bad.yaml");
		g_autoptr(GPtrArray) none = NULL;

		write_file(bad, "- just a list\n");
		none = launch_save_manifest_find(bad, wanted, &error);
		g_assert_null(none);
		g_assert_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID);
	}
}

static void
test_locate(
	Fixture       *f,
	gconstpointer  data
){
	g_autoptr(GError) error = NULL;
	g_autoptr(GPtrArray) quail = NULL;
	g_autoptr(GPtrArray) tide = NULL;
	g_autofree gchar *roaming = NULL;
	g_autofree gchar *userdata = NULL;
	g_autofree gchar *share = in_home(".local/share/tiderunner/saves");
	g_autofree gchar *dat = in_home(".tiderunner/deep/er/best.dat");

	(void)data;
	write_saves(f, "1");
	/* the manifest writes QuailStudio; Windows names match in any case */
	{
		g_autofree gchar *from = g_build_filename(f->prefix, "drive_c/users/steamuser/AppData/Roaming/QuailStudio", NULL);
		g_autofree gchar *to = g_build_filename(f->prefix, "drive_c/users/steamuser/AppData/Roaming/quailstudio", NULL);

		g_assert_cmpint(g_rename(from, to), ==, 0);
	}
	quail = launch_saves_locate(f->saves, f->quail, &error);
	g_assert_no_error(error);
	/* the save folder in the prefix and the *.sav in the install folder; not the config */
	g_assert_cmpuint(quail->len, ==, 2);
	roaming = g_build_filename(f->prefix, "drive_c/users/steamuser/AppData/Roaming/quailstudio/Quail", NULL);
	userdata = g_build_filename(f->steam, "steamapps/common/QuailQuest/userdata/profile.sav", NULL);
	g_assert_true(g_ptr_array_find_with_equal_func(quail, roaming, g_str_equal, NULL));
	g_assert_true(g_ptr_array_find_with_equal_func(quail, userdata, g_str_equal, NULL));

	/* with saves.include_config the settings come too */
	g_assert_true(launch_config_set_boolean(f->config, "saves.include_config", TRUE, &error));
	g_clear_pointer(&quail, g_ptr_array_unref);
	quail = launch_saves_locate(f->saves, f->quail, &error);
	g_assert_cmpuint(quail->len, ==, 3);

	/* native: an XDG folder and a deep glob */
	tide = launch_saves_locate(f->saves, f->tide, &error);
	g_assert_no_error(error);
	g_assert_cmpuint(tide->len, ==, 2);
	g_assert_true(g_ptr_array_find_with_equal_func(tide, share, g_str_equal, NULL));
	g_assert_true(g_ptr_array_find_with_equal_func(tide, dat, g_str_equal, NULL));
}

/* -- backups and restores ------------------------------------------------------- */

static LaunchSaveResult *
backup_one(
	Fixture          *f,
	LaunchItem       *item,
	LaunchSavesFlags  flags
){
	g_autoptr(GError) error = NULL;
	g_autoptr(GPtrArray) items = g_ptr_array_new();
	g_autoptr(GPtrArray) results = NULL;

	g_ptr_array_add(items, item);
	results = launch_saves_backup(f->saves, items, "manual", flags, NULL, &error);
	g_assert_no_error(error);
	g_assert_cmpuint(results->len, ==, 1);
	return launch_save_result_copy(g_ptr_array_index(results, 0));
}

/* every format writes and restores */
static void
test_formats(
	Fixture       *f,
	gconstpointer  data
){
	static const gchar * const formats[] = { "tar.zst", "tar.gz", "tar.xz", "tar.bz2", "tar", "zip", NULL };
	g_autofree gchar *slot = g_build_filename(f->prefix, "drive_c/users/steamuser/AppData/Roaming/QuailStudio/Quail/slot1.sav",
	                                          NULL);
	guint i;

	(void)data;
	write_saves(f, "1");
	for (i = 0; formats[i] != NULL; i++)
	{
		g_autoptr(GError) error = NULL;
		g_autoptr(LaunchSaveResult) result = NULL;
		g_autoptr(GPtrArray) restored = NULL;
		g_autofree gchar *text = NULL;

		g_assert_true(launch_config_set_string(f->config, "saves.format", formats[i], &error));
		g_assert_true(launch_config_set_int(f->config, "saves.compression_level", i == 0 ? 19 : 0, &error));
		result = backup_one(f, f->quail, LAUNCH_SAVES_NONE);
		g_assert_cmpint(result->status, ==, LAUNCH_SAVE_CREATED);
		g_assert_true(g_str_has_suffix(result->backup->path, formats[i]));
		g_assert_cmpstr(result->backup->format, ==, formats[i]);
		g_assert_cmpint(result->backup->files, ==, 2);
		g_assert_cmpint(result->backup->size, >, 0);

		/* change the save, then put the backup back */
		write_file(slot, "overwritten");
		g_assert_true(launch_saves_restore(f->saves, f->quail, result->backup->id, FALSE, &restored, &error));
		g_assert_no_error(error);
		g_assert_cmpuint(restored->len, ==, 2);
		text = read_file(slot);
		g_assert_cmpstr(text, ==, "quail slot 1");
	}
}

static void
test_restore_safety_and_changes(
	Fixture       *f,
	gconstpointer  data
){
	g_autoptr(GError) error = NULL;
	g_autoptr(LaunchSaveResult) first = NULL;
	g_autoptr(LaunchSaveResult) same = NULL;
	g_autoptr(LaunchSaveResult) second = NULL;
	g_autoptr(GPtrArray) backups = NULL;
	g_autofree gchar *run = in_home(".local/share/tiderunner/saves/run.json");
	g_autofree gchar *text = NULL;
	LaunchSaveBackup *safety;

	(void)data;
	write_saves(f, "A");
	first = backup_one(f, f->tide, LAUNCH_SAVES_ONLY_CHANGED);
	g_assert_cmpint(first->status, ==, LAUNCH_SAVE_CREATED);
	g_assert_cmpint(first->backup->files, ==, 2);

	/* nothing changed: skipped */
	same = backup_one(f, f->tide, LAUNCH_SAVES_ONLY_CHANGED);
	g_assert_cmpint(same->status, ==, LAUNCH_SAVE_UNCHANGED);
	g_assert_null(same->backup);

	/* changed: a new one */
	write_saves(f, "B");
	second = backup_one(f, f->tide, LAUNCH_SAVES_ONLY_CHANGED);
	g_assert_cmpint(second->status, ==, LAUNCH_SAVE_CREATED);

	/* restoring the first keeps a safety backup of B */
	g_assert_true(launch_saves_restore(f->saves, f->tide, first->backup->id, TRUE, NULL, &error));
	g_assert_no_error(error);
	text = read_file(run);
	g_assert_cmpstr(text, ==, "tide run A");
	backups = launch_library_list_save_backups(f->library, launch_item_get_id(f->tide));
	g_assert_cmpuint(backups->len, ==, 3);
	safety = g_ptr_array_index(backups, 0);
	g_assert_cmpstr(safety->reason, ==, "before-restore");

	/* restoring the newest (0) is the safety backup: B again */
	g_assert_true(launch_saves_restore(f->saves, f->tide, 0, FALSE, NULL, &error));
	g_clear_pointer(&text, g_free);
	text = read_file(run);
	g_assert_cmpstr(text, ==, "tide run B");

	/* another item's backup is refused */
	g_assert_false(launch_saves_restore(f->saves, f->quail, first->backup->id, FALSE, NULL, &error));
	g_assert_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NOT_FOUND);
}

static void
test_prune_and_delete(
	Fixture       *f,
	gconstpointer  data
){
	g_autoptr(GError) error = NULL;
	g_autoptr(GPtrArray) backups = NULL;
	g_autofree gchar *oldest_path = NULL;
	guint i;

	(void)data;
	g_assert_true(launch_config_set_int(f->config, "saves.keep", 2, &error));
	write_saves(f, "x");
	for (i = 0; i < 4; i++)
	{
		g_autoptr(LaunchSaveResult) result = backup_one(f, f->tide, LAUNCH_SAVES_NONE);

		g_assert_cmpint(result->status, ==, LAUNCH_SAVE_CREATED);
		if (i == 0)
			oldest_path = g_strdup(result->backup->path);
	}
	/* each backup prunes: two remain, the oldest file is gone */
	backups = launch_library_list_save_backups(f->library, launch_item_get_id(f->tide));
	g_assert_cmpuint(backups->len, ==, 2);
	g_assert_false(g_file_test(oldest_path, G_FILE_TEST_EXISTS));

	g_assert_true(launch_saves_delete_backup(f->saves, ((LaunchSaveBackup *)g_ptr_array_index(backups, 0))->id, &error));
	g_assert_false(g_file_test(((LaunchSaveBackup *)g_ptr_array_index(backups, 0))->path, G_FILE_TEST_EXISTS));
	g_clear_pointer(&backups, g_ptr_array_unref);
	backups = launch_library_list_save_backups(f->library, launch_item_get_id(f->tide));
	g_assert_cmpuint(backups->len, ==, 1);
}

/* paths added by hand, and an item without any */
static void
test_user_paths(
	Fixture       *f,
	gconstpointer  data
){
	g_autoptr(GError) error = NULL;
	g_autoptr(LaunchItem) other = launch_item_new("Homebrew Thing", LAUNCH_ITEM_KIND_GAME, LAUNCH_PROVIDER_PATH,
	                                               "/bin/false");
	g_autoptr(LaunchSaveResult) none = NULL;
	g_autoptr(LaunchSaveResult) made = NULL;
	g_auto(GStrv) paths = NULL;
	g_autofree gchar *save = in_home(".local/share/homebrew/slot.bin");

	(void)data;
	g_assert_true(launch_library_add_item(f->library, other, NULL, &error));
	none = backup_one(f, other, LAUNCH_SAVES_NONE);
	g_assert_cmpint(none->status, ==, LAUNCH_SAVE_NO_SAVES);
	g_assert_nonnull(strstr(none->message, "saves path"));

	g_assert_false(launch_saves_add_user_path(f->saves, other, "relative/path", &error));
	g_assert_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID);
	g_clear_error(&error);
	g_assert_true(launch_saves_add_user_path(f->saves, other, "~/.local/share/homebrew", &error));
	g_assert_true(launch_saves_add_user_path(f->saves, other, "<xdgConfig>/homebrew.ini", &error));
	g_assert_true(launch_saves_add_user_path(f->saves, other, "~/.local/share/homebrew", &error));
	paths = launch_saves_get_user_paths(f->saves, other);
	g_assert_cmpuint(g_strv_length(paths), ==, 2);
	write_file(save, "bits");
	made = backup_one(f, other, LAUNCH_SAVES_NONE);
	g_assert_cmpint(made->status, ==, LAUNCH_SAVE_CREATED);
	g_assert_cmpint(made->backup->files, ==, 1);
	g_assert_true(launch_saves_remove_user_path(f->saves, other, "<xdgConfig>/homebrew.ini", &error));
	g_strfreev(paths);
	paths = launch_saves_get_user_paths(f->saves, other);
	g_assert_cmpuint(g_strv_length(paths), ==, 1);
}

/* an archive naming ../ or an absolute path writes nothing outside its roots */
static void
test_hostile_archive(
	Fixture       *f,
	gconstpointer  data
){
	g_autoptr(GError) error = NULL;
	g_autofree gchar *archive = in_dir(f, "evil.tar");
	g_autofree gchar *target = in_dir(f, "target");
	g_autofree gchar *escaped = in_dir(f, "escaped");
	g_autofree gchar *manifest = NULL;
	g_autoptr(GPtrArray) restored = g_ptr_array_new_with_free_func(g_free);
	static const gchar * const names[] = { "saves/0/../../escaped", "/tmp/absolute", "saves/7/nope", "saves/0/ok", NULL };
	struct archive *a = archive_write_new();
	struct archive_entry *entry;
	guint i;

	(void)data;
	manifest = g_strdup_printf("librelaunch_save_backup: 1\nitem: \"x\"\nroots:\n  - index: 0\n    kind: dir\n"
	                           "    path: \"%s\"\n", target);
	archive_write_set_format_pax_restricted(a);
	g_assert_cmpint(archive_write_open_filename(a, archive), ==, ARCHIVE_OK);
	entry = archive_entry_new();
	archive_entry_set_pathname(entry, "librelaunch-backup.yaml");
	archive_entry_set_filetype(entry, AE_IFREG);
	archive_entry_set_perm(entry, 0600);
	archive_entry_set_size(entry, (la_int64_t)strlen(manifest));
	archive_write_header(a, entry);
	archive_write_data(a, manifest, strlen(manifest));
	archive_entry_free(entry);
	for (i = 0; names[i] != NULL; i++)
	{
		entry = archive_entry_new();
		archive_entry_set_pathname(entry, names[i]);
		archive_entry_set_filetype(entry, AE_IFREG);
		archive_entry_set_perm(entry, 0600);
		archive_entry_set_size(entry, 4);
		archive_write_header(a, entry);
		archive_write_data(a, "evil", 4);
		archive_entry_free(entry);
	}
	archive_write_close(a);
	archive_write_free(a);

	g_test_expect_message("Launch", G_LOG_LEVEL_WARNING, "*skipping saves/0/../../escaped*");
	g_test_expect_message("Launch", G_LOG_LEVEL_WARNING, "*skipping /tmp/absolute*");
	g_test_expect_message("Launch", G_LOG_LEVEL_WARNING, "*skipping saves/7/nope*");
	g_assert_true(launch_save_archive_restore(archive, FALSE, restored, &error));
	g_test_assert_expected_messages();
	g_assert_no_error(error);
	g_assert_cmpuint(restored->len, ==, 1);
	g_assert_false(g_file_test(escaped, G_FILE_TEST_EXISTS));
	{
		g_autofree gchar *ok = g_build_filename(target, "ok", NULL);

		g_assert_true(g_file_test(ok, G_FILE_TEST_IS_REGULAR));
	}

	/* not a backup at all */
	{
		g_autofree gchar *plain = in_dir(f, "plain.tar");

		a = archive_write_new();
		archive_write_set_format_pax_restricted(a);
		archive_write_open_filename(a, plain);
		entry = archive_entry_new();
		archive_entry_set_pathname(entry, "readme.txt");
		archive_entry_set_filetype(entry, AE_IFREG);
		archive_entry_set_size(entry, 2);
		archive_write_header(a, entry);
		archive_write_data(a, "hi", 2);
		archive_entry_free(entry);
		archive_write_close(a);
		archive_write_free(a);
		g_assert_false(launch_save_archive_restore(plain, TRUE, NULL, &error));
		g_assert_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID);
	}
}

/* -- automation ----------------------------------------------------------------------- */

static void
on_backed_up(
	LaunchSaves      *saves,
	LaunchSaveBackup *backup,
	gpointer          user_data
){
	Fixture *f = user_data;

	(void)saves;
	(void)backup;
	g_main_loop_quit(f->loop);
}

static gboolean
on_timeout(
	gpointer user_data
){
	g_main_loop_quit(user_data);
	return G_SOURCE_REMOVE;
}

/* saves.auto_backup: after a session ends, and before a launch */
static void
test_auto_backup(
	Fixture       *f,
	gconstpointer  data
){
	g_autoptr(GError) error = NULL;
	g_autoptr(GPtrArray) backups = NULL;
	LaunchSession *session;
	guint timeout;

	(void)data;
	write_saves(f, "auto");
	g_assert_true(launch_config_set_string(f->config, "saves.auto_backup", "both", &error));
	g_signal_connect(f->saves, "backed-up", G_CALLBACK(on_backed_up), f);

	/* before-launch runs inline; after-exit when /bin/true ends */
	session = launch_service_launch(f->service, f->tide, NULL, &error);
	g_assert_no_error(error);
	g_assert_nonnull(session);
	backups = launch_library_list_save_backups(f->library, launch_item_get_id(f->tide));
	g_assert_cmpuint(backups->len, ==, 1);
	g_assert_cmpstr(((LaunchSaveBackup *)g_ptr_array_index(backups, 0))->reason, ==, "before-launch");

	/* the saves change while it "runs"; the exit backs them up */
	write_saves(f, "changed");
	timeout = g_timeout_add_seconds(10, on_timeout, f->loop);
	g_main_loop_run(f->loop);
	g_source_remove(timeout);
	g_clear_pointer(&backups, g_ptr_array_unref);
	backups = launch_library_list_save_backups(f->library, launch_item_get_id(f->tide));
	g_assert_cmpuint(backups->len, ==, 2);
	g_assert_cmpstr(((LaunchSaveBackup *)g_ptr_array_index(backups, 0))->reason, ==, "after-exit");
	g_signal_handlers_disconnect_by_data(f->saves, f);
}

static guint routine_signals = 0;

static void
on_routine_backed_up(
	LaunchSaves      *saves,
	LaunchSaveBackup *backup,
	gpointer          user_data
){
	Fixture *f = user_data;

	(void)saves;
	(void)backup;
	if (++routine_signals == 2)
		g_main_loop_quit(f->loop);
}

/* the routine backs up every item with changed saves, asynchronously */
static void
test_routine(
	Fixture       *f,
	gconstpointer  data
){
	g_autoptr(GPtrArray) all = NULL;
	guint timeout;
	guint i;
	guint done = 0;

	(void)data;
	write_saves(f, "routine");
	g_signal_connect(f->saves, "backed-up", G_CALLBACK(on_routine_backed_up), f);
	launch_saves_run_routine(f->saves);
	/* two items have saves: wait for both (or give up after ten seconds) */
	timeout = g_timeout_add_seconds(10, on_timeout, f->loop);
	g_main_loop_run(f->loop);
	if (routine_signals == 2)
		g_source_remove(timeout);
	g_signal_handlers_disconnect_by_data(f->saves, f);
	all = launch_library_list_save_backups(f->library, NULL);
	for (i = 0; i < all->len; i++)
		done += g_strcmp0(((LaunchSaveBackup *)g_ptr_array_index(all, i))->reason, "scheduled") == 0;
	g_assert_cmpuint(done, ==, 2);
}

/* -- the manifest download -------------------------------------------------------- */

static guint manifest_requests = 0;
static guint manifest_not_modified = 0;

static void
manifest_handler(
	SoupServer        *server,
	SoupServerMessage *msg,
	const gchar       *path,
	GHashTable        *query,
	gpointer           user_data
){
	const gchar *if_none = soup_message_headers_get_one(soup_server_message_get_request_headers(msg), "If-None-Match");

	(void)server;
	(void)query;
	(void)user_data;
	if (g_strcmp0(path, "/ludusavi/manifest.yaml") != 0)
	{
		soup_server_message_set_status(msg, 404, NULL);
		return;
	}
	manifest_requests++;
	if (g_strcmp0(if_none, "\"v1\"") == 0)
	{
		manifest_not_modified++;
		soup_server_message_set_status(msg, 304, NULL);
		return;
	}
	soup_message_headers_append(soup_server_message_get_response_headers(msg), "ETag", "\"v1\"");
	soup_server_message_set_status(msg, 200, NULL);
	soup_server_message_set_response(msg, "application/yaml", SOUP_MEMORY_STATIC, manifest_text, strlen(manifest_text));
}

typedef struct
{
	GMainContext *context;
	GMainLoop    *loop;
	gchar        *base;
	GMutex        lock;
	GCond         ready;
} Server;

static gpointer
server_thread(
	gpointer data
){
	Server *server = data;
	g_autoptr(SoupServer) soup = NULL;
	g_autoptr(GError) error = NULL;
	GSList *uris;

	g_main_context_push_thread_default(server->context);
	soup = soup_server_new(NULL, NULL);
	soup_server_add_handler(soup, NULL, manifest_handler, NULL, NULL);
	g_assert_true(soup_server_listen_local(soup, 0, SOUP_SERVER_LISTEN_IPV4_ONLY, &error));
	uris = soup_server_get_uris(soup);
	g_mutex_lock(&server->lock);
	server->base = g_strdup_printf("http://127.0.0.1:%d", g_uri_get_port(uris->data));
	g_cond_signal(&server->ready);
	g_mutex_unlock(&server->lock);
	g_slist_free_full(uris, (GDestroyNotify)g_uri_unref);
	g_main_loop_run(server->loop);
	g_main_context_pop_thread_default(server->context);
	return NULL;
}

static void
test_manifest_download(
	Fixture       *f,
	gconstpointer  data
){
	g_autoptr(GError) error = NULL;
	g_autofree gchar *path = NULL;
	g_autofree gchar *text = NULL;
	Server server;
	GThread *thread;

	(void)data;
	memset(&server, 0, sizeof(server));
	server.context = g_main_context_new();
	server.loop = g_main_loop_new(server.context, FALSE);
	g_mutex_init(&server.lock);
	g_cond_init(&server.ready);
	thread = g_thread_new("manifest-server", server_thread, &server);
	g_mutex_lock(&server.lock);
	while (server.base == NULL)
		g_cond_wait(&server.ready, &server.lock);
	g_mutex_unlock(&server.lock);
	g_setenv("LAUNCH_INFO_BASE_URL", server.base, TRUE);

	/* no local manifest: the cached download */
	g_assert_true(launch_config_set_string(f->config, "saves.manifest", "", &error));
	path = launch_saves_get_manifest(f->saves, FALSE, NULL, &error);
	g_assert_null(path);
	g_assert_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NOT_FOUND);
	g_clear_error(&error);

	g_assert_true(launch_saves_update_manifest(f->saves, FALSE, NULL, &error));
	g_assert_no_error(error);
	g_assert_cmpuint(manifest_requests, ==, 1);
	path = launch_saves_get_manifest(f->saves, FALSE, NULL, &error);
	text = read_file(path);
	g_assert_cmpstr(text, ==, manifest_text);

	/* fresh: no request; forced: a conditional one, answered 304 */
	g_assert_true(launch_saves_update_manifest(f->saves, FALSE, NULL, &error));
	g_assert_cmpuint(manifest_requests, ==, 1);
	g_assert_true(launch_saves_update_manifest(f->saves, TRUE, NULL, &error));
	g_assert_cmpuint(manifest_requests, ==, 2);
	g_assert_cmpuint(manifest_not_modified, ==, 1);

	/* and locating works from the downloaded copy */
	write_saves(f, "dl");
	{
		g_autoptr(GPtrArray) paths = launch_saves_locate(f->saves, f->tide, &error);

		g_assert_cmpuint(paths->len, ==, 2);
	}

	g_unsetenv("LAUNCH_INFO_BASE_URL");
	g_main_loop_quit(server.loop);
	g_thread_join(thread);
	g_main_loop_unref(server.loop);
	g_main_context_unref(server.context);
	g_free(server.base);
	g_mutex_clear(&server.lock);
	g_cond_clear(&server.ready);
}

int
main(
	int    argc,
	char **argv
){
	g_setenv("GIO_USE_PROXY_RESOLVER", "dummy", TRUE);
	g_test_init(&argc, &argv, NULL);
#define ADD(path, func) g_test_add(path, Fixture, NULL, fixture_setup, func, fixture_teardown)
	ADD("/saves/manifest", test_manifest);
	ADD("/saves/locate", test_locate);
	ADD("/saves/formats", test_formats);
	ADD("/saves/restore-safety-and-changes", test_restore_safety_and_changes);
	ADD("/saves/prune-and-delete", test_prune_and_delete);
	ADD("/saves/user-paths", test_user_paths);
	ADD("/saves/hostile-archive", test_hostile_archive);
	ADD("/saves/auto-backup", test_auto_backup);
	ADD("/saves/routine", test_routine);
	ADD("/saves/manifest-download", test_manifest_download);
#undef ADD
	return g_test_run();
}
