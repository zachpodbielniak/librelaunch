/* launch-lua-runtime.c - sandboxed Lua (LuaJIT) plugins
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * One lua_State per plugin:
 *
 * - a custom allocator caps the state at plugins.lua_max_memory_mb;
 * - every call runs under an instruction budget (plugins.lua_max_
 *   instructions), counted by a hook; the JIT is off so the hook always
 *   fires;
 * - only base (without dofile, loadfile, load, loadstring, require,
 *   module, getfenv, setfenv, collectgarbage), table, string (without
 *   dump), math, bit and os.time/clock/date are there: no io, no os
 *   beyond the clock, no debug, package, ffi or jit;
 * - the `launch` table is the host API (launch-plugin-host.c), each call
 *   checked against the plugin's grants.
 *
 * The entry script runs once at load, then register() if it defines one;
 * hooks are global functions on_HOOK (dashes as underscores) taking one
 * table and, for before-launch and command, returning one.
 */

#ifdef LAUNCH_HAVE_LUA

#include <stdlib.h>
#include <string.h>

#include <lua.h>
#include <lauxlib.h>
#include <lualib.h>
#include <luajit.h>

#include "plugin/launch-plugin-private.h"

/* instructions between two budget checks */
#define LUA_HOOK_STEP (1000)

/* how deep tables are converted to and from GVariant */
#define LUA_MAX_DEPTH (8)

/* the registry key of the plugin's script providers */
#define PROVIDERS_KEY "librelaunch.providers"

#define LAUNCH_TYPE_LUA_RUNTIME (launch_lua_runtime_get_type ())
G_DECLARE_FINAL_TYPE(LaunchLuaRuntime, launch_lua_runtime, LAUNCH, LUA_RUNTIME, GObject)

struct _LaunchLuaRuntime
{
	GObject       parent_instance;

	lua_State    *L;
	LaunchPlugin *plugin;          /* weak: the manager owns both */
	gsize         used;
	gsize         max_memory;
	gint64        max_instructions;
	gint64        executed;
	gint          hook_step;
	gboolean      over_budget;
	gboolean      over_memory;
	GError       *host_error;      /* the host error that ended a call */
};

static void launch_lua_runtime_iface_init(LaunchPluginRuntimeInterface *iface);

G_DEFINE_FINAL_TYPE_WITH_CODE(LaunchLuaRuntime, launch_lua_runtime, G_TYPE_OBJECT,
                              G_IMPLEMENT_INTERFACE(LAUNCH_TYPE_PLUGIN_RUNTIME, launch_lua_runtime_iface_init))

/* -- limits ------------------------------------------------------------------ */

static void *
lua_alloc(
	void   *ud,
	void   *ptr,
	size_t  osize,
	size_t  nsize
){
	LaunchLuaRuntime *self = ud;
	gsize old = ptr != NULL ? osize : 0;
	void *grown;

	if (nsize == 0)
	{
		free(ptr);
		self->used -= old;
		return NULL;
	}
	if (nsize > old && self->used - old + nsize > self->max_memory)
	{
		self->over_memory = TRUE;
		return NULL;
	}
	grown = realloc(ptr, nsize);
	if (grown == NULL)
		return nsize <= old ? ptr : NULL;
	self->used = self->used - old + nsize;
	return grown;
}

static LaunchLuaRuntime *
runtime_of(
	lua_State *L
){
	void *ud = NULL;

	lua_getallocf(L, &ud);
	return ud;
}

static void
count_hook(
	lua_State *L,
	lua_Debug *ar
){
	LaunchLuaRuntime *self = runtime_of(L);

	(void)ar;
	self->executed += self->hook_step;
	if (self->executed <= self->max_instructions)
		return;
	self->over_budget = TRUE;
	/* from now on at every instruction, so a pcall cannot swallow it for long */
	self->hook_step = 1;
	lua_sethook(L, count_hook, LUA_MASKCOUNT, 1);
	luaL_error(L, "instruction limit exceeded");
}

static int
traceback_handler(
	lua_State *L
){
	const char *message = lua_tostring(L, 1);

	luaL_traceback(L, L, message != NULL ? message : "(error object is not a string)", 1);
	return 1;
}

/*
 * Calls the function below @nargs arguments under a fresh budget; every
 * failure becomes a GError (the host's own code when a host call ended it).
 */
static gboolean
protected_call(
	LaunchLuaRuntime  *self,
	gint               nargs,
	gint               nresults,
	const gchar       *what,
	GError           **error
){
	lua_State *L = self->L;
	gint base;
	gint status;

	base = lua_gettop(L) - nargs;
	lua_pushcfunction(L, traceback_handler);
	lua_insert(L, base);
	self->executed = 0;
	self->over_budget = FALSE;
	self->over_memory = FALSE;
	g_clear_error(&self->host_error);
	self->hook_step = LUA_HOOK_STEP;
	lua_sethook(L, count_hook, LUA_MASKCOUNT, LUA_HOOK_STEP);
	status = lua_pcall(L, nargs, nresults, base);
	lua_sethook(L, NULL, 0, 0);
	lua_remove(L, base);
	if (status == 0 && !self->over_budget && !self->over_memory)
		return TRUE;

	if (self->over_memory || status == LUA_ERRMEM)
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_PLUGIN, "%s: %s: memory limit of %" G_GSIZE_FORMAT " MiB exceeded",
		            launch_plugin_get_id(self->plugin), what, self->max_memory / (1024 * 1024));
	else if (self->over_budget)
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_PLUGIN, "%s: %s: instruction limit of %" G_GINT64_FORMAT " exceeded",
		            launch_plugin_get_id(self->plugin), what, self->max_instructions);
	else if (self->host_error != NULL)
		g_set_error(error, self->host_error->domain, self->host_error->code, "%s: %s", what, self->host_error->message);
	else
	{
		const char *message = lua_tostring(L, -1);

		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_PLUGIN, "%s: %s: %s", launch_plugin_get_id(self->plugin), what,
		            message != NULL ? message : "error");
	}
	if (status != 0)
		lua_pop(L, 1);
	return FALSE;
}

/* -- GVariant <-> Lua ----------------------------------------------------------- */

static void
push_variant(
	lua_State *L,
	GVariant  *value,
	guint      depth
){
	if (value == NULL || depth > LUA_MAX_DEPTH)
	{
		lua_pushnil(L);
		return;
	}
	if (g_variant_is_of_type(value, G_VARIANT_TYPE_VARIANT))
	{
		g_autoptr(GVariant) inner = g_variant_get_variant(value);

		push_variant(L, inner, depth + 1);
	}
	else if (g_variant_is_of_type(value, G_VARIANT_TYPE_STRING) ||
	         g_variant_is_of_type(value, G_VARIANT_TYPE_OBJECT_PATH))
		lua_pushstring(L, g_variant_get_string(value, NULL));
	else if (g_variant_is_of_type(value, G_VARIANT_TYPE_BOOLEAN))
		lua_pushboolean(L, g_variant_get_boolean(value));
	else if (g_variant_is_of_type(value, G_VARIANT_TYPE_INT32))
		lua_pushnumber(L, g_variant_get_int32(value));
	else if (g_variant_is_of_type(value, G_VARIANT_TYPE_INT64))
		lua_pushnumber(L, (lua_Number)g_variant_get_int64(value));
	else if (g_variant_is_of_type(value, G_VARIANT_TYPE_UINT32))
		lua_pushnumber(L, g_variant_get_uint32(value));
	else if (g_variant_is_of_type(value, G_VARIANT_TYPE_DOUBLE))
		lua_pushnumber(L, g_variant_get_double(value));
	else if (g_variant_is_of_type(value, G_VARIANT_TYPE_DICTIONARY))
	{
		GVariantIter iter;
		GVariant *entry;

		lua_newtable(L);
		g_variant_iter_init(&iter, value);
		while ((entry = g_variant_iter_next_value(&iter)) != NULL)
		{
			g_autoptr(GVariant) key = g_variant_get_child_value(entry, 0);
			g_autoptr(GVariant) item = g_variant_get_child_value(entry, 1);

			if (g_variant_is_of_type(key, G_VARIANT_TYPE_STRING))
			{
				push_variant(L, item, depth + 1);
				lua_setfield(L, -2, g_variant_get_string(key, NULL));
			}
			g_variant_unref(entry);
		}
	}
	else if (g_variant_is_container(value))
	{
		gsize i;

		lua_newtable(L);
		for (i = 0; i < g_variant_n_children(value); i++)
		{
			g_autoptr(GVariant) child = g_variant_get_child_value(value, i);

			push_variant(L, child, depth + 1);
			lua_rawseti(L, -2, (int)(i + 1));
		}
	}
	else
		lua_pushnil(L);
}

/* whether the table at @index is a non-empty sequence 1..n */
static gsize
sequence_length(
	lua_State *L,
	gint       index
){
	gsize n = lua_objlen(L, index);
	gsize count = 0;

	if (n == 0)
		return 0;
	lua_pushnil(L);
	while (lua_next(L, index) != 0)
	{
		count++;
		lua_pop(L, 1);
	}
	return count == n ? n : 0;
}

static GVariant *
to_variant(
	lua_State *L,
	gint       index,
	guint      depth
){
	index = index < 0 ? lua_gettop(L) + index + 1 : index;
	switch (lua_type(L, index))
	{
	case LUA_TSTRING:
		return g_variant_new_string(lua_tostring(L, index));
	case LUA_TBOOLEAN:
		return g_variant_new_boolean(lua_toboolean(L, index));
	case LUA_TNUMBER:
	{
		lua_Number n = lua_tonumber(L, index);

		if (n == (lua_Number)(gint64)n)
			return g_variant_new_int64((gint64)n);
		return g_variant_new_double(n);
	}
	case LUA_TTABLE:
	{
		GVariantBuilder builder;
		gsize n;
		gsize i;

		if (depth > LUA_MAX_DEPTH)
			return g_variant_new_string("");
		n = sequence_length(L, index);
		if (n > 0)
		{
			gboolean strings = TRUE;

			for (i = 1; i <= n && strings; i++)
			{
				lua_rawgeti(L, index, (int)i);
				strings = lua_type(L, -1) == LUA_TSTRING;
				lua_pop(L, 1);
			}
			g_variant_builder_init(&builder, strings ? G_VARIANT_TYPE_STRING_ARRAY : G_VARIANT_TYPE("av"));
			for (i = 1; i <= n; i++)
			{
				lua_rawgeti(L, index, (int)i);
				if (strings)
					g_variant_builder_add(&builder, "s", lua_tostring(L, -1));
				else
					g_variant_builder_add(&builder, "v", to_variant(L, -1, depth + 1));
				lua_pop(L, 1);
			}
			return g_variant_builder_end(&builder);
		}
		g_variant_builder_init(&builder, G_VARIANT_TYPE_VARDICT);
		lua_pushnil(L);
		while (lua_next(L, index) != 0)
		{
			if (lua_type(L, -2) == LUA_TSTRING && lua_type(L, -1) != LUA_TFUNCTION)
				g_variant_builder_add(&builder, "{sv}", lua_tostring(L, -2), to_variant(L, -1, depth + 1));
			lua_pop(L, 1);
		}
		return g_variant_builder_end(&builder);
	}
	default:
		return g_variant_new_string("");
	}
}

/* -- the launch table ---------------------------------------------------------- */

/* the plugin's host error as a Lua error (the GError is kept for the caller) */
static int
raise_host_error(
	lua_State *L,
	GError    *error
){
	LaunchLuaRuntime *self = runtime_of(L);
	const gchar *message = error->message;

	g_clear_error(&self->host_error);
	self->host_error = error;
	return luaL_error(L, "%s", message);
}

static LaunchPlugin *
plugin_of(
	lua_State *L
){
	return runtime_of(L)->plugin;
}

static int
api_log(
	lua_State *L
){
	launch_plugin_host_log(plugin_of(L), luaL_checkstring(L, 1));
	return 0;
}

static int
api_item(
	lua_State *L
){
	g_autoptr(GVariant) item = launch_plugin_host_item(plugin_of(L), luaL_checkstring(L, 1));

	if (item == NULL)
	{
		lua_pushnil(L);
		return 1;
	}
	g_variant_ref_sink(item);
	push_variant(L, item, 0);
	return 1;
}

static int
api_find(
	lua_State *L
){
	g_auto(GStrv) ids = launch_plugin_host_find(plugin_of(L), luaL_checkstring(L, 1));
	guint i;

	lua_newtable(L);
	for (i = 0; ids[i] != NULL; i++)
	{
		lua_pushstring(L, ids[i]);
		lua_rawseti(L, -2, (int)(i + 1));
	}
	return 1;
}

static int
tag_common(
	lua_State *L,
	gboolean   add
){
	GError *error = NULL;

	if (!launch_plugin_host_tag(plugin_of(L), luaL_checkstring(L, 1), luaL_checkstring(L, 2), add, &error))
		return raise_host_error(L, error);
	return 0;
}

static int
api_tag(
	lua_State *L
){
	return tag_common(L, TRUE);
}

static int
api_untag(
	lua_State *L
){
	return tag_common(L, FALSE);
}

static int
api_note(
	lua_State *L
){
	GError *error = NULL;

	if (!launch_plugin_host_note(plugin_of(L), luaL_checkstring(L, 1), luaL_checkstring(L, 2), &error))
		return raise_host_error(L, error);
	return 0;
}

static int
api_set_metadata(
	lua_State *L
){
	GError *error = NULL;

	if (!launch_plugin_host_set_metadata(plugin_of(L), luaL_checkstring(L, 1), luaL_checkstring(L, 2),
	                                     luaL_checkstring(L, 3), &error))
		return raise_host_error(L, error);
	return 0;
}

static int
api_launch(
	lua_State *L
){
	GError *error = NULL;

	if (!launch_plugin_host_launch(plugin_of(L), luaL_checkstring(L, 1), luaL_optstring(L, 2, NULL), &error))
		return raise_host_error(L, error);
	return 0;
}

static int
api_setting(
	lua_State *L
){
	const gchar *value = launch_plugin_get_setting(plugin_of(L), luaL_checkstring(L, 1));

	if (value != NULL)
		lua_pushstring(L, value);
	else
		lua_pushnil(L);
	return 1;
}

static int
api_storage_get(
	lua_State *L
){
	g_autofree gchar *value = launch_plugin_storage_get(plugin_of(L), luaL_checkstring(L, 1));

	if (value != NULL)
		lua_pushstring(L, value);
	else
		lua_pushnil(L);
	return 1;
}

static int
api_storage_set(
	lua_State *L
){
	GError *error = NULL;

	if (!launch_plugin_storage_set(plugin_of(L), luaL_checkstring(L, 1), luaL_optstring(L, 2, NULL), &error))
		return raise_host_error(L, error);
	return 0;
}

static int
api_register_command(
	lua_State *L
){
	GError *error = NULL;

	if (!launch_plugin_register_command(plugin_of(L), luaL_checkstring(L, 1), luaL_optstring(L, 2, ""), &error))
		return raise_host_error(L, error);
	return 0;
}

/*
 * launch.register_provider{ id=, name=, scan=function() -> {{ref=, title=,
 * kind=}, ...}, command=function(ref, title) -> {argv...} }: a provider
 * implemented by this plugin.  Only while registering.
 */
static int
api_register_provider(
	lua_State *L
){
	LaunchLuaRuntime *self = runtime_of(L);
	LaunchPlugin *plugin = self->plugin;
	g_autoptr(LaunchProvider) provider = NULL;
	GError *error = NULL;
	const gchar *id;
	const gchar *name;
	gboolean can_scan;
	LaunchApp *app;

	luaL_checktype(L, 1, LUA_TTABLE);
	if (!launch_plugin_is_registering(plugin))
		return raise_host_error(L, g_error_new_literal(LAUNCH_ERROR, LAUNCH_ERROR_DENIED,
		                                               "providers are registered only at load time"));
	lua_getfield(L, 1, "id");
	id = lua_tostring(L, -1);
	lua_getfield(L, 1, "name");
	name = lua_tostring(L, -1);
	lua_getfield(L, 1, "command");
	if (id == NULL || lua_type(L, -1) != LUA_TFUNCTION)
		return luaL_error(L, "register_provider needs id and command");
	lua_getfield(L, 1, "scan");
	can_scan = lua_type(L, -1) == LUA_TFUNCTION;
	lua_pop(L, 2);

	/* remember the table: the provider calls back into it */
	lua_getfield(L, LUA_REGISTRYINDEX, PROVIDERS_KEY);
	lua_pushvalue(L, 1);
	lua_setfield(L, -2, id);
	lua_pop(L, 1);

	app = launch_plugin_get_app(plugin);
	provider = launch_script_provider_new(plugin, LAUNCH_PLUGIN_RUNTIME(self), id, name != NULL ? name : id, can_scan);
	if (app == NULL ||
	    !launch_provider_registry_register(launch_service_get_providers(launch_app_get_service(app)), provider, &error))
	{
		lua_pop(L, 2);
		return raise_host_error(L, error != NULL ? error
		                                         : g_error_new_literal(LAUNCH_ERROR, LAUNCH_ERROR_PLUGIN, "no app"));
	}
	lua_pop(L, 2);
	return 0;
}

static void
open_api(
	LaunchLuaRuntime *self
){
	static const luaL_Reg functions[] = {
		{ "log", api_log },
		{ "item", api_item },
		{ "find", api_find },
		{ "tag", api_tag },
		{ "untag", api_untag },
		{ "note", api_note },
		{ "set_metadata", api_set_metadata },
		{ "launch", api_launch },
		{ "setting", api_setting },
		{ "storage_get", api_storage_get },
		{ "storage_set", api_storage_set },
		{ "register_command", api_register_command },
		{ "register_provider", api_register_provider },
		{ NULL, NULL },
	};
	lua_State *L = self->L;
	guint i;

	lua_newtable(L);
	for (i = 0; functions[i].name != NULL; i++)
	{
		lua_pushcfunction(L, functions[i].func);
		lua_setfield(L, -2, functions[i].name);
	}
	lua_pushstring(L, launch_plugin_get_id(self->plugin));
	lua_setfield(L, -2, "plugin_id");
	lua_pushstring(L, launch_get_version_string());
	lua_setfield(L, -2, "version");
	lua_setglobal(L, "launch");
	lua_newtable(L);
	lua_setfield(L, LUA_REGISTRYINDEX, PROVIDERS_KEY);
}

/* -- the sandbox ------------------------------------------------------------------ */

static void
open_library(
	lua_State     *L,
	const char    *name,
	lua_CFunction  open
){
	lua_pushcfunction(L, open);
	lua_pushstring(L, name);
	lua_call(L, 1, 0);
}

static void
open_sandbox(
	lua_State *L
){
	static const char * const base_removed[] = {
		"dofile", "loadfile", "load", "loadstring", "getfenv", "setfenv", "gcinfo", "require", "module",
		"collectgarbage", "newproxy", NULL
	};
	static const char * const os_kept[] = { "time", "clock", "date", NULL };
	guint i;

	open_library(L, "", luaopen_base);
	open_library(L, LUA_TABLIBNAME, luaopen_table);
	open_library(L, LUA_STRLIBNAME, luaopen_string);
	open_library(L, LUA_MATHLIBNAME, luaopen_math);
	open_library(L, LUA_BITLIBNAME, luaopen_bit);
	open_library(L, LUA_OSLIBNAME, luaopen_os);
	for (i = 0; base_removed[i] != NULL; i++)
	{
		lua_pushnil(L);
		lua_setglobal(L, base_removed[i]);
	}
	/* string.dump makes bytecode */
	lua_getglobal(L, LUA_STRLIBNAME);
	lua_pushnil(L);
	lua_setfield(L, -2, "dump");
	lua_pop(L, 1);
	/* os: the clock only */
	lua_getglobal(L, LUA_OSLIBNAME);
	lua_newtable(L);
	for (i = 0; os_kept[i] != NULL; i++)
	{
		lua_getfield(L, -2, os_kept[i]);
		lua_setfield(L, -2, os_kept[i]);
	}
	lua_remove(L, -2);
	lua_setglobal(L, LUA_OSLIBNAME);
	/* the module table must not hand the full os back */
	lua_getfield(L, LUA_REGISTRYINDEX, "_LOADED");
	if (lua_istable(L, -1))
	{
		lua_getglobal(L, LUA_OSLIBNAME);
		lua_setfield(L, -2, LUA_OSLIBNAME);
	}
	lua_pop(L, 1);
}

/* -- the runtime --------------------------------------------------------------------- */

static void
lua_runtime_unload(
	LaunchPluginRuntime *runtime
){
	LaunchLuaRuntime *self = LAUNCH_LUA_RUNTIME(runtime);

	if (self->L != NULL)
		lua_close(self->L);
	self->L = NULL;
	g_clear_error(&self->host_error);
}

static gboolean
lua_runtime_load(
	LaunchPluginRuntime  *runtime,
	LaunchPlugin         *plugin,
	GError              **error
){
	LaunchLuaRuntime *self = LAUNCH_LUA_RUNTIME(runtime);
	g_autoptr(GError) local = NULL;
	g_autofree gchar *source = NULL;
	gsize length;
	gboolean ok;

	self->plugin = plugin;
	if (!g_file_get_contents(launch_plugin_get_entry_path(plugin), &source, &length, &local))
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_PLUGIN, "%s: %s", launch_plugin_get_id(plugin), local->message);
		return FALSE;
	}
	/* text only: no precompiled bytecode */
	if (length > LAUNCH_PLUGIN_MAX_SOURCE || memchr(source, '\0', length) != NULL || (length > 0 && source[0] == 0x1b))
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_PLUGIN, "%s: the entry is not a Lua text file",
		            launch_plugin_get_id(plugin));
		return FALSE;
	}
	self->L = lua_newstate(lua_alloc, self);
	if (self->L == NULL)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_PLUGIN, "%s: cannot create a Lua state",
		            launch_plugin_get_id(plugin));
		return FALSE;
	}
	luaJIT_setmode(self->L, 0, LUAJIT_MODE_ENGINE | LUAJIT_MODE_OFF);
	open_sandbox(self->L);
	open_api(self);

	if (luaL_loadbuffer(self->L, source, length, launch_plugin_get_entry_path(plugin)) != 0)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_PLUGIN, "%s: %s", launch_plugin_get_id(plugin),
		            lua_tostring(self->L, -1));
		lua_runtime_unload(runtime);
		return FALSE;
	}
	/* the chunk, then register(), while registration is allowed */
	launch_plugin_set_registering(plugin, TRUE);
	ok = protected_call(self, 0, 0, "load", error);
	if (ok)
	{
		lua_getglobal(self->L, "register");
		if (lua_isfunction(self->L, -1))
			ok = protected_call(self, 0, 0, "register()", error);
		else
			lua_pop(self->L, 1);
	}
	launch_plugin_set_registering(plugin, FALSE);
	if (!ok)
		lua_runtime_unload(runtime);
	return ok;
}

/* "before-launch" -> "on_before_launch" */
static gchar *
function_for(
	const gchar *hook
){
	gchar *name = g_strconcat("on_", hook, NULL);

	g_strdelimit(name, "-:", '_');
	return name;
}

/* provider-scan / provider-command: the plugin's provider table */
static gboolean
call_provider(
	LaunchLuaRuntime  *self,
	const gchar       *hook,
	GVariant          *payload,
	GVariant         **result,
	GError           **error
){
	lua_State *L = self->L;
	const gchar *id = NULL;
	gboolean scan = g_strcmp0(hook, "provider-scan") == 0;

	g_variant_lookup(payload, "provider", "&s", &id);
	lua_getfield(L, LUA_REGISTRYINDEX, PROVIDERS_KEY);
	lua_getfield(L, -1, id != NULL ? id : "");
	if (!lua_istable(L, -1))
	{
		lua_pop(L, 2);
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NOT_FOUND, "no provider \"%s\" in this plugin", id);
		return FALSE;
	}
	lua_getfield(L, -1, scan ? "scan" : "command");
	lua_remove(L, -2);
	lua_remove(L, -2);
	if (!scan)
	{
		const gchar *ref = "";
		const gchar *title = "";

		g_variant_lookup(payload, "ref", "&s", &ref);
		g_variant_lookup(payload, "title", "&s", &title);
		lua_pushstring(L, ref);
		lua_pushstring(L, title);
	}
	if (!protected_call(self, scan ? 0 : 2, 1, scan ? "scan()" : "command()", error))
		return FALSE;
	if (result != NULL && lua_istable(L, -1))
		*result = g_variant_ref_sink(to_variant(L, -1, 0));
	lua_pop(L, 1);
	return TRUE;
}

static gboolean
lua_runtime_call_hook(
	LaunchPluginRuntime  *runtime,
	const gchar          *hook,
	GVariant             *payload,
	GVariant            **result,
	GError              **error
){
	LaunchLuaRuntime *self = LAUNCH_LUA_RUNTIME(runtime);
	g_autofree gchar *function = NULL;
	lua_State *L = self->L;

	if (L == NULL)
	{
		g_set_error_literal(error, LAUNCH_ERROR, LAUNCH_ERROR_PLUGIN, "the plugin is not loaded");
		return FALSE;
	}
	if (g_str_has_prefix(hook, "provider-"))
		return call_provider(self, hook, payload, result, error);
	function = function_for(hook);
	lua_getglobal(L, function);
	if (!lua_isfunction(L, -1))
	{
		/* a hook it does not handle */
		lua_pop(L, 1);
		return TRUE;
	}
	push_variant(L, payload, 0);
	if (!protected_call(self, 1, 1, function, error))
		return FALSE;
	if (result != NULL)
	{
		if (lua_istable(L, -1))
			*result = g_variant_ref_sink(to_variant(L, -1, 0));
		else if (lua_type(L, -1) == LUA_TSTRING)
		{
			GVariantDict dict;

			/* a bare string answers a command */
			g_variant_dict_init(&dict, NULL);
			g_variant_dict_insert(&dict, "output", "s", lua_tostring(L, -1));
			*result = g_variant_ref_sink(g_variant_dict_end(&dict));
		}
	}
	lua_pop(L, 1);
	return TRUE;
}

static void
launch_lua_runtime_iface_init(
	LaunchPluginRuntimeInterface *iface
){
	iface->load = lua_runtime_load;
	iface->call_hook = lua_runtime_call_hook;
	iface->unload = lua_runtime_unload;
}

static void
launch_lua_runtime_finalize(
	GObject *object
){
	lua_runtime_unload(LAUNCH_PLUGIN_RUNTIME(object));
	G_OBJECT_CLASS(launch_lua_runtime_parent_class)->finalize(object);
}

static void
launch_lua_runtime_class_init(
	LaunchLuaRuntimeClass *klass
){
	G_OBJECT_CLASS(klass)->finalize = launch_lua_runtime_finalize;
}

static void
launch_lua_runtime_init(
	LaunchLuaRuntime *self
){
	self->max_memory = 64 * 1024 * 1024;
	self->max_instructions = 10000000;
}

LaunchPluginRuntime *
launch_lua_runtime_new(
	LaunchConfig *config
){
	LaunchLuaRuntime *self = g_object_new(LAUNCH_TYPE_LUA_RUNTIME, NULL);

	if (config != NULL)
	{
		self->max_memory = (gsize)MAX(config->plugins.lua_max_memory_mb, 1) * 1024 * 1024;
		self->max_instructions = MAX(config->plugins.lua_max_instructions, 1000);
	}
	return LAUNCH_PLUGIN_RUNTIME(self);
}

#endif /* LAUNCH_HAVE_LUA */
