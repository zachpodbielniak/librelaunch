/* test-plugins.c - the plugin manager and its Lua, Tallow and native runtimes
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Plugins are written into a scratch plugins.dirs directory; each test
 * builds a LaunchApp over a scratch library with the plugins it enables.
 */

#include "launch-test-util.h"

typedef struct
{
	gchar     *dir;
	gchar     *plugins;
	LaunchApp *app;
	GMainLoop *loop;
} Fixture;

static void
write_plugin(
	Fixture     *f,
	const gchar *id,
	const gchar *manifest_rest,
	const gchar *entry,
	const gchar *source
){
	g_autofree gchar *dir = g_build_filename(f->plugins, id, NULL);
	g_autofree gchar *manifest_path = g_build_filename(dir, "plugin.yaml", NULL);
	g_autofree gchar *entry_path = g_build_filename(dir, entry, NULL);
	g_autofree gchar *manifest = g_strdup_printf("id: %s\nentry: %s\n%s", id, entry, manifest_rest);

	g_assert_cmpint(g_mkdir_with_parents(dir, 0700), ==, 0);
	g_assert_true(g_file_set_contents(manifest_path, manifest, -1, NULL));
	g_assert_true(g_file_set_contents(entry_path, source, -1, NULL));
}

static void
fixture_setup(
	Fixture       *f,
	gconstpointer  data
){
	(void)data;
	f->dir = launch_test_tmpdir();
	f->plugins = g_build_filename(f->dir, "plugins", NULL);
	g_assert_cmpint(g_mkdir_with_parents(f->plugins, 0700), ==, 0);
	f->loop = g_main_loop_new(NULL, FALSE);
}

/* starts an app with @enable (NULL-terminated) and @grants */
static void
start_app(
	Fixture             *f,
	const gchar * const *enable,
	const gchar * const *grants
){
	g_autoptr(GError) error = NULL;
	g_autoptr(LaunchConfig) config = launch_config_new();
	g_autofree gchar *db = g_build_filename(f->dir, "library.db", NULL);
	g_autofree gchar *logs = g_build_filename(f->dir, "logs", NULL);
	const gchar *dirs[2];
	const gchar *none[1] = { NULL };

	dirs[0] = f->plugins;
	dirs[1] = NULL;
	g_assert_true(launch_config_set_string(config, "library.database", db, &error));
	g_assert_true(launch_config_set_string(config, "launch.log_dir", logs, &error));
	g_assert_true(launch_config_set_boolean(config, "launch.systemd_scope", FALSE, &error));
	g_assert_true(launch_config_set_string_list(config, "plugins.dirs", dirs, &error));
	g_assert_true(launch_config_set_string_list(config, "plugins.enable", enable != NULL ? enable : none, &error));
	g_assert_true(launch_config_set_string_list(config, "plugins.grants", grants != NULL ? grants : none, &error));
	g_assert_no_error(error);
	f->app = launch_app_new(config);
	g_assert_true(launch_app_startup(f->app, &error));
	g_assert_no_error(error);
	launch_service_set_uses_scopes(launch_app_get_service(f->app), FALSE);
}

static void
fixture_teardown(
	Fixture       *f,
	gconstpointer  data
){
	(void)data;
	g_clear_object(&f->app);
	g_main_loop_unref(f->loop);
	launch_test_rmdir(f->dir);
	g_free(f->plugins);
	g_free(f->dir);
}

static LaunchPlugin *
plugin(
	Fixture     *f,
	const gchar *id
){
	return launch_plugin_manager_lookup(launch_app_get_plugins(f->app), id);
}

static gchar *
run(
	Fixture      *f,
	const gchar  *id,
	const gchar  *command,
	const gchar  *argument,
	GError      **error
){
	gchar *output = NULL;

	if (!launch_plugin_manager_run_command(launch_app_get_plugins(f->app), id, command, argument, &output, error))
		return NULL;
	return output;
}

static gboolean
has_lua(
	void
){
	g_auto(GStrv) runtimes = launch_plugin_runtime_list_supported();

	return g_strv_contains((const gchar * const *)runtimes, "lua");
}

#define LUA_MANIFEST(hooks, caps) "runtime: lua\nhooks: [" hooks "]\ncapabilities: [" caps "]\n"

/* -- opt-in and manifests ------------------------------------------------- */

static void
test_opt_in(
	Fixture       *f,
	gconstpointer  data
){
	static const gchar *enable[] = { "on", NULL };

	(void)data;
	write_plugin(f, "on", "runtime: crispy\n", "plugin.so", "not really a library");
	write_plugin(f, "off", "runtime: crispy\n", "plugin.so", "not really a library");
	write_plugin(f, "bad-entry", "runtime: lua\n", "../escape.lua", "x");
	g_test_expect_message("Launch", G_LOG_LEVEL_WARNING, "*must be a file inside the plugin*");
	g_test_expect_message("Launch", G_LOG_LEVEL_WARNING, "*plugin on did not load*");
	start_app(f, enable, NULL);
	g_test_assert_expected_messages();

	/* found but not enabled: never loaded, never run */
	g_assert_nonnull(plugin(f, "off"));
	g_assert_false(launch_plugin_is_loaded(plugin(f, "off")));
	g_assert_null(launch_plugin_get_load_error(plugin(f, "off")));
	/* enabled but broken: the error is kept, the rest still works */
	g_assert_false(launch_plugin_is_loaded(plugin(f, "on")));
	g_assert_nonnull(launch_plugin_get_load_error(plugin(f, "on")));
	/* a manifest whose entry leaves its directory is refused */
	g_assert_null(plugin(f, "bad-entry"));
}

/* -- Lua ------------------------------------------------------------------ */

static void
test_lua_sandbox(
	Fixture       *f,
	gconstpointer  data
){
	static const gchar *enable[] = { "box", NULL };
	g_autoptr(GError) error = NULL;
	g_autofree gchar *checked = NULL;
	g_autofree gchar *loop_out = NULL;
	g_autofree gchar *memory_out = NULL;
	g_autofree gchar *again = NULL;

	(void)data;
	if (!has_lua())
	{
		g_test_skip("built without LuaJIT");
		return;
	}
	write_plugin(f, "box", LUA_MANIFEST("command", ""), "main.lua",
	             "function register()\n"
	             "  launch.register_command('check', 'sandbox')\n"
	             "  launch.register_command('spin', 'forever')\n"
	             "  launch.register_command('eat', 'memory')\n"
	             "end\n"
	             "function on_command(ev)\n"
	             "  if ev.command == 'check' then\n"
	             "    local gone = {io, require, load, loadstring, dofile, loadfile, debug, package, jit, ffi,\n"
	             "                  os.execute, os.getenv, os.remove, string.dump}\n"
	             "    for k, v in pairs(gone) do return 'present: ' .. k end\n"
	             "    return 'sandbox ok ' .. type(os.time()) .. ' ' .. launch.plugin_id\n"
	             "  elseif ev.command == 'spin' then\n"
	             "    while true do end\n"
	             "  elseif ev.command == 'eat' then\n"
	             "    local t = {} for i = 1, 1e9 do t[i] = string.rep('x', 1024) .. i end\n"
	             "  end\n"
	             "end\n");
	start_app(f, enable, NULL);
	g_assert_true(launch_plugin_is_loaded(plugin(f, "box")));

	checked = run(f, "box", "check", NULL, &error);
	g_assert_no_error(error);
	g_assert_cmpstr(checked, ==, "sandbox ok number box");

	/* an endless loop ends at the instruction budget, quickly */
	loop_out = run(f, "box", "spin", NULL, &error);
	g_assert_null(loop_out);
	g_assert_error(error, LAUNCH_ERROR, LAUNCH_ERROR_PLUGIN);
	g_assert_nonnull(strstr(error->message, "instruction limit"));
	g_clear_error(&error);

	/* so does memory */
	memory_out = run(f, "box", "eat", NULL, &error);
	g_assert_null(memory_out);
	g_assert_error(error, LAUNCH_ERROR, LAUNCH_ERROR_PLUGIN);
	g_assert_nonnull(strstr(error->message, "memory limit"));
	g_clear_error(&error);

	/* and the plugin still works afterwards */
	again = run(f, "box", "check", NULL, &error);
	g_assert_no_error(error);
	g_assert_cmpstr(again, ==, "sandbox ok number box");
}

static const gchar *tagger =
	"function on_item_added(ev) launch.tag(ev.id, 'seen') end\n";

static void
test_lua_capabilities(
	Fixture       *f,
	gconstpointer  data
){
	static const gchar *enable[] = { "tagger", NULL };
	g_autoptr(GError) error = NULL;
	g_autoptr(LaunchItem) item = NULL;
	LaunchItem *stored;

	(void)data;
	if (!has_lua())
	{
		g_test_skip("built without LuaJIT");
		return;
	}
	write_plugin(f, "tagger", LUA_MANIFEST("item-added", "write"), "main.lua", tagger);
	start_app(f, enable, NULL);

	/* asked for write, but not granted: the hook is refused and logged */
	item = launch_item_new("Ungranted", LAUNCH_ITEM_KIND_GAME, LAUNCH_PROVIDER_PATH, "/bin/true");
	g_test_expect_message("Launch", G_LOG_LEVEL_WARNING, "*may not write*plugins.grants*tagger:write*");
	g_assert_true(launch_library_add_item(launch_app_get_library(f->app), item, NULL, &error));
	g_test_assert_expected_messages();
	stored = launch_library_get_item_by_id(launch_app_get_library(f->app), launch_item_get_id(item));
	g_assert_false(g_strv_contains(launch_item_get_tags(stored), "seen"));
}

static void
test_lua_granted(
	Fixture       *f,
	gconstpointer  data
){
	static const gchar *enable[] = { "tagger", NULL };
	static const gchar *grants[] = { "tagger:write", NULL };
	g_autoptr(GError) error = NULL;
	g_autoptr(LaunchItem) item = NULL;
	LaunchItem *stored;

	(void)data;
	if (!has_lua())
	{
		g_test_skip("built without LuaJIT");
		return;
	}
	write_plugin(f, "tagger", LUA_MANIFEST("item-added", "write"), "main.lua", tagger);
	start_app(f, enable, grants);
	item = launch_item_new("Granted", LAUNCH_ITEM_KIND_GAME, LAUNCH_PROVIDER_PATH, "/bin/true");
	g_assert_true(launch_library_add_item(launch_app_get_library(f->app), item, NULL, &error));
	stored = launch_library_get_item_by_id(launch_app_get_library(f->app), launch_item_get_id(item));
	g_assert_true(g_strv_contains(launch_item_get_tags(stored), "seen"));
}

/* before-launch: environment for one item, a veto for another */
static void
on_ended(
	LaunchService *service,
	LaunchSession *session,
	gpointer       user_data
){
	(void)service;
	(void)session;
	g_main_loop_quit(user_data);
}

static void
test_before_launch(
	Fixture       *f,
	gconstpointer  data
){
	static const gchar *enable[] = { "gate", NULL };
	g_autoptr(GError) error = NULL;
	g_autoptr(LaunchItem) item = NULL;
	g_autoptr(LaunchItem) blocked = NULL;
	g_autofree gchar *log = NULL;
	LaunchService *service;
	LaunchSession *session;

	(void)data;
	if (!has_lua())
	{
		g_test_skip("built without LuaJIT");
		return;
	}
	write_plugin(f, "gate", LUA_MANIFEST("before-launch", ""), "main.lua",
	             "function on_before_launch(ev)\n"
	             "  if ev.title == 'Blocked' then return { veto = 'not today' } end\n"
	             "  return { env = { GATE_SAYS = 'hi ' .. ev.title }, append = { 'GATE_SAYS' } }\n"
	             "end\n");
	start_app(f, enable, NULL);
	service = launch_app_get_service(f->app);

	/* printenv NAME prints what the plugin set, through the appended argument */
	item = launch_item_new("Echo", LAUNCH_ITEM_KIND_APP, LAUNCH_PROVIDER_PATH, "printenv");
	g_assert_true(launch_library_add_item(launch_app_get_library(f->app), item, NULL, &error));
	g_signal_connect(service, "session-ended", G_CALLBACK(on_ended), f->loop);
	session = launch_service_launch(service, launch_library_get_item_by_id(launch_app_get_library(f->app),
	                                                                        launch_item_get_id(item)), NULL, &error);
	g_assert_no_error(error);
	g_assert_nonnull(session);
	g_object_ref(session);
	g_main_loop_run(f->loop);
	g_assert_true(g_file_get_contents(launch_session_get_log_path(session), &log, NULL, NULL));
	g_assert_cmpstr(log, ==, "hi Echo\n");
	g_object_unref(session);

	/* a veto stops the launch with the plugin's reason */
	blocked = launch_item_new("Blocked", LAUNCH_ITEM_KIND_APP, LAUNCH_PROVIDER_PATH, "/bin/true");
	g_assert_true(launch_library_add_item(launch_app_get_library(f->app), blocked, NULL, &error));
	g_assert_null(launch_service_launch(service, launch_library_get_item_by_id(launch_app_get_library(f->app),
	                                                                            launch_item_get_id(blocked)), NULL, &error));
	g_assert_error(error, LAUNCH_ERROR, LAUNCH_ERROR_DENIED);
	g_assert_nonnull(strstr(error->message, "not today"));
}

/* a provider written in Lua: scanned on the worker thread, launched */
typedef struct
{
	GMainLoop *loop;
	guint      added;
	GError    *error;
} ScanWait;

static void
on_scanned(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	ScanWait *wait = user_data;

	launch_service_scan_finish(LAUNCH_SERVICE(source), result, &wait->added, NULL, &wait->error);
	g_main_loop_quit(wait->loop);
}

static void
test_script_provider(
	Fixture       *f,
	gconstpointer  data
){
	static const gchar *enable[] = { "maker", NULL };
	g_autoptr(GError) error = NULL;
	g_autoptr(LaunchCommand) command = NULL;
	g_autofree gchar *line = NULL;
	LaunchItem *item;
	ScanWait wait;

	(void)data;
	if (!has_lua())
	{
		g_test_skip("built without LuaJIT");
		return;
	}
	write_plugin(f, "maker", LUA_MANIFEST("", ""), "main.lua",
	             "function register()\n"
	             "  launch.register_provider{ id = 'scripted', name = 'Scripted',\n"
	             "    scan = function() return { { ref = 'one', title = 'First', kind = 'tool' },\n"
	             "                               { ref = 'two', title = 'Second' } } end,\n"
	             "    command = function(ref, title) return { argv = { 'echo', ref, title }, env = { X = '1' } } end }\n"
	             "end\n");
	start_app(f, enable, NULL);
	memset(&wait, 0, sizeof(wait));
	wait.loop = f->loop;
	launch_service_scan_async(launch_app_get_service(f->app), "scripted", NULL, on_scanned, &wait);
	g_main_loop_run(f->loop);
	g_assert_no_error(wait.error);
	g_assert_cmpuint(wait.added, ==, 2);
	item = launch_library_find_item(launch_app_get_library(f->app), "scripted", "one");
	g_assert_nonnull(item);
	g_assert_cmpint(launch_item_get_kind(item), ==, LAUNCH_ITEM_KIND_TOOL);
	command = launch_service_build_command(launch_app_get_service(f->app), item, NULL, &error);
	g_assert_no_error(error);
	line = launch_command_to_string(command);
	g_assert_cmpstr(line, ==, "X=1 echo one First");
}

static void
test_storage_and_settings(
	Fixture       *f,
	gconstpointer  data
){
	static const gchar *enable[] = { "keeper", NULL };
	g_autoptr(GError) error = NULL;
	g_autofree gchar *first = NULL;
	g_autofree gchar *second = NULL;

	(void)data;
	if (!has_lua())
	{
		g_test_skip("built without LuaJIT");
		return;
	}
	write_plugin(f, "keeper", LUA_MANIFEST("command", "") "settings:\n  greeting: howdy\n", "main.lua",
	             "function register() launch.register_command('bump', 'count') end\n"
	             "function on_command(ev)\n"
	             "  local n = tonumber(launch.storage_get('n') or '0') + 1\n"
	             "  launch.storage_set('n', tostring(n))\n"
	             "  return launch.setting('greeting') .. ' ' .. n\n"
	             "end\n");
	start_app(f, enable, NULL);
	first = run(f, "keeper", "bump", NULL, &error);
	second = run(f, "keeper", "bump", NULL, &error);
	g_assert_no_error(error);
	g_assert_cmpstr(first, ==, "howdy 1");
	g_assert_cmpstr(second, ==, "howdy 2");
	{
		g_autofree gchar *stored = launch_plugin_storage_get(plugin(f, "keeper"), "n");

		g_assert_cmpstr(stored, ==, "2");
	}
}

/* -- Tallow ------------------------------------------------------------------ */

static void
test_tallow(
	Fixture       *f,
	gconstpointer  data
){
	static const gchar *enable[] = { "tlw", NULL };
	g_autoptr(GError) error = NULL;
	g_autofree gchar *hello = NULL;
	g_autofree gchar *named = NULL;
	g_auto(GStrv) runtimes = launch_plugin_runtime_list_supported();

	(void)data;
	if (!g_strv_contains((const gchar * const *)runtimes, "tallow"))
	{
		g_test_skip("built without Tallow (suet)");
		return;
	}
	write_plugin(f, "tlw", "runtime: tallow\nhooks: [command]\n", "main.tlw",
	             "import launch;\n\n"
	             "fn plugin_register() {\n\tregister_command(\"hi\", \"Say hi\");\n}\n\n"
	             "fn on_command(ev: Event) -> own ?str {\n"
	             "\tif ev.argument == \"\" {\n\t\treturn some \"hi there\".dup();\n\t}\n"
	             "\treturn some \"hi ${ev.argument}\".dup();\n}\n");
	start_app(f, enable, NULL);
	g_assert_true(launch_plugin_is_loaded(plugin(f, "tlw")));
	hello = run(f, "tlw", "hi", NULL, &error);
	g_assert_no_error(error);
	g_assert_cmpstr(hello, ==, "hi there");
	named = run(f, "tlw", "hi", "you", &error);
	g_assert_cmpstr(named, ==, "hi you");
}

/* -- native ------------------------------------------------------------------- */

static void
test_native(
	Fixture       *f,
	gconstpointer  data
){
	static const gchar *enable[] = { "native", "old-abi", NULL };
	g_autoptr(GError) error = NULL;
	g_autofree gchar *count = NULL;

	(void)data;
	write_plugin(f, "native", "runtime: crispy\nhooks: [command]\n", "plugin.c",
	             "#include <librelaunch.h>\n"
	             "extern const guint launch_plugin_abi_version;\n"
	             "gboolean launch_plugin_register(LaunchPlugin *plugin, GError **error);\n"
	             "const guint launch_plugin_abi_version = LAUNCH_PLUGIN_ABI_VERSION;\n"
	             "static gboolean\ncommand(LaunchPlugin *p, const gchar *h, GVariant *payload, GVariant **result,\n"
	             "        gpointer d, GError **e)\n{\n"
	             "\tconst gchar *arg = \"\";\n"
	             "\t(void)p; (void)h; (void)d; (void)e;\n"
	             "\tg_variant_lookup(payload, \"argument\", \"&s\", &arg);\n"
	             "\t*result = g_variant_new_parsed(\"{'output': <%s>}\", arg);\n"
	             "\treturn TRUE;\n}\n"
	             "gboolean\nlaunch_plugin_register(LaunchPlugin *plugin, GError **error)\n{\n"
	             "\tlaunch_plugin_connect_hook(plugin, LAUNCH_HOOK_COMMAND, command, NULL, NULL);\n"
	             "\treturn launch_plugin_register_command(plugin, \"echo\", \"Echo\", error);\n}\n");
	write_plugin(f, "old-abi", "runtime: crispy\n", "plugin.c",
	             "#include <librelaunch.h>\n"
	             "extern const guint launch_plugin_abi_version;\n"
	             "gboolean launch_plugin_register(LaunchPlugin *plugin, GError **error);\n"
	             "const guint launch_plugin_abi_version = 99;\n"
	             "gboolean launch_plugin_register(LaunchPlugin *plugin, GError **error)\n"
	             "{\n\t(void)plugin; (void)error;\n\treturn TRUE;\n}\n");
	g_test_expect_message("Launch", G_LOG_LEVEL_WARNING, "*old-abi did not load*plugin ABI*");
	start_app(f, enable, NULL);
	g_test_assert_expected_messages();
	g_assert_true(launch_plugin_is_loaded(plugin(f, "native")));
	g_assert_false(launch_plugin_is_loaded(plugin(f, "old-abi")));
	count = run(f, "native", "echo", "from C", &error);
	g_assert_no_error(error);
	g_assert_cmpstr(count, ==, "from C");
}

int
main(
	int    argc,
	char **argv
){
	g_test_init(&argc, &argv, NULL);
#define ADD(path, func) g_test_add(path, Fixture, NULL, fixture_setup, func, fixture_teardown)
	ADD("/plugins/opt-in", test_opt_in);
	ADD("/plugins/lua/sandbox", test_lua_sandbox);
	ADD("/plugins/lua/capability-refused", test_lua_capabilities);
	ADD("/plugins/lua/capability-granted", test_lua_granted);
	ADD("/plugins/lua/before-launch", test_before_launch);
	ADD("/plugins/lua/script-provider", test_script_provider);
	ADD("/plugins/lua/storage-and-settings", test_storage_and_settings);
	ADD("/plugins/tallow", test_tallow);
	ADD("/plugins/native", test_native);
#undef ADD
	return g_test_run();
}
