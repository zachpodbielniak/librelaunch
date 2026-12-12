/* launch-script-provider.c - providers written in a plugin's script
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * launch.register_provider{id=, name=, scan=, command=} in a Lua plugin
 * becomes one of these: a LaunchProvider (and LaunchImporter when it has
 * scan) whose calls go to the plugin's functions through its runtime,
 * with the "provider-scan" and "provider-command" hooks.  Scans run on
 * the service's worker thread but a script interpreter belongs to the
 * main thread, so the call is sent there and waited for.
 *
 *   scan()               -> { {ref=, title=, kind=, description=}, ... }
 *   command(ref, title)  -> { "program", "arg", ... }  or
 *                           { argv = {...}, cwd = "...", env = {K = V} }
 */

#include <string.h>

#include "plugin/launch-plugin-private.h"

#define LAUNCH_TYPE_SCRIPT_PROVIDER (launch_script_provider_get_type ())
G_DECLARE_FINAL_TYPE(LaunchScriptProvider, launch_script_provider, LAUNCH, SCRIPT_PROVIDER, LaunchProvider)

struct _LaunchScriptProvider
{
	LaunchProvider        parent_instance;

	gchar                *id;
	gchar                *name;
	gboolean              can_scan;
	LaunchPlugin         *plugin;      /* strong */
	LaunchPluginRuntime  *runtime;     /* strong */
	GMainContext         *context;     /* where the runtime lives */
};

static void launch_script_provider_importer_init(LaunchImporterInterface *iface);

G_DEFINE_FINAL_TYPE_WITH_CODE(LaunchScriptProvider, launch_script_provider, LAUNCH_TYPE_PROVIDER,
                              G_IMPLEMENT_INTERFACE(LAUNCH_TYPE_IMPORTER, launch_script_provider_importer_init))

static const gchar *
script_get_id(
	LaunchProvider *provider
){
	return LAUNCH_SCRIPT_PROVIDER(provider)->id;
}

static const gchar *
script_get_name(
	LaunchProvider *provider
){
	return LAUNCH_SCRIPT_PROVIDER(provider)->name;
}

/* a call into the runtime, made on its own thread */
typedef struct
{
	LaunchScriptProvider *self;
	const gchar          *hook;
	GVariant             *payload;
	GVariant             *result;
	GError               *error;
	gboolean              ok;
	gboolean              done;
	GMutex                lock;
	GCond                 cond;
} Call;

static gboolean
run_call(
	gpointer user_data
){
	Call *call = user_data;

	call->ok = launch_plugin_runtime_call_hook(call->self->runtime, call->hook, call->payload, &call->result,
	                                           &call->error);
	g_mutex_lock(&call->lock);
	call->done = TRUE;
	g_cond_signal(&call->cond);
	g_mutex_unlock(&call->lock);
	return G_SOURCE_REMOVE;
}

static GVariant *
call_runtime(
	LaunchScriptProvider  *self,
	const gchar           *hook,
	GVariant              *payload,
	GError               **error
){
	Call call;

	memset(&call, 0, sizeof(call));
	call.self = self;
	call.hook = hook;
	call.payload = g_variant_ref_sink(payload);
	g_mutex_init(&call.lock);
	g_cond_init(&call.cond);
	if (g_main_context_is_owner(self->context))
		run_call(&call);
	else
	{
		g_main_context_invoke(self->context, run_call, &call);
		g_mutex_lock(&call.lock);
		while (!call.done)
			g_cond_wait(&call.cond, &call.lock);
		g_mutex_unlock(&call.lock);
	}
	g_mutex_clear(&call.lock);
	g_cond_clear(&call.cond);
	g_variant_unref(call.payload);
	if (!call.ok)
	{
		g_propagate_error(error, call.error);
		g_clear_pointer(&call.result, g_variant_unref);
		return NULL;
	}
	if (call.result == NULL)
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_PROVIDER, "%s: %s returned nothing", self->id, hook);
	return call.result;
}

/* a string member of an a{sv}, or "" */
static const gchar *
member(
	GVariant    *dict,
	const gchar *key
){
	const gchar *value = NULL;

	if (dict == NULL || !g_variant_is_of_type(dict, G_VARIANT_TYPE_VARDICT) ||
	    !g_variant_lookup(dict, key, "&s", &value))
		return "";
	return value;
}

static LaunchCommand *
script_build_command(
	LaunchProvider  *provider,
	LaunchItem      *item,
	LaunchProfile   *profile,
	GError         **error
){
	LaunchScriptProvider *self = LAUNCH_SCRIPT_PROVIDER(provider);
	g_autoptr(GVariant) answer = NULL;
	g_autoptr(GVariant) argv_value = NULL;
	g_autoptr(GVariant) env = NULL;
	g_autoptr(LaunchCommand) command = NULL;
	g_autofree const gchar **argv = NULL;
	GVariantDict dict;

	(void)profile;
	g_variant_dict_init(&dict, NULL);
	g_variant_dict_insert(&dict, "provider", "s", self->id);
	g_variant_dict_insert(&dict, "ref", "s", launch_item_get_provider_ref(item));
	g_variant_dict_insert(&dict, "title", "s", launch_item_get_title(item));
	answer = call_runtime(self, "provider-command", g_variant_dict_end(&dict), error);
	if (answer == NULL)
		return NULL;
	/* a plain list is the argv; a table may add cwd and env */
	if (g_variant_is_of_type(answer, G_VARIANT_TYPE_STRING_ARRAY))
		argv_value = g_variant_ref(answer);
	else if (g_variant_is_of_type(answer, G_VARIANT_TYPE_VARDICT))
	{
		argv_value = g_variant_lookup_value(answer, "argv", G_VARIANT_TYPE_STRING_ARRAY);
		env = g_variant_lookup_value(answer, "env", G_VARIANT_TYPE_VARDICT);
	}
	if (argv_value == NULL || g_variant_n_children(argv_value) == 0)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_PROVIDER, "%s: command() must return the program and its arguments",
		            self->id);
		return NULL;
	}
	argv = g_variant_get_strv(argv_value, NULL);
	command = launch_command_new(argv);
	if (*member(answer, "cwd") != '\0')
		launch_command_set_cwd(command, member(answer, "cwd"));
	if (env != NULL)
	{
		GVariantIter iter;
		const gchar *key;
		GVariant *value;

		g_variant_iter_init(&iter, env);
		while (g_variant_iter_next(&iter, "{&sv}", &key, &value))
		{
			if (g_variant_is_of_type(value, G_VARIANT_TYPE_STRING))
				launch_command_set_env(command, key, g_variant_get_string(value, NULL));
			g_variant_unref(value);
		}
	}
	return g_steal_pointer(&command);
}

static GPtrArray *
script_scan(
	LaunchImporter  *importer,
	GCancellable    *cancellable,
	GError         **error
){
	LaunchScriptProvider *self = LAUNCH_SCRIPT_PROVIDER(importer);
	g_autoptr(GVariant) answer = NULL;
	GVariantDict dict;
	GPtrArray *results;
	gsize i;

	(void)cancellable;
	results = g_ptr_array_new_with_free_func((GDestroyNotify)launch_scan_result_free);
	if (!self->can_scan)
		return results;
	g_variant_dict_init(&dict, NULL);
	g_variant_dict_insert(&dict, "provider", "s", self->id);
	answer = call_runtime(self, "provider-scan", g_variant_dict_end(&dict), error);
	if (answer == NULL)
	{
		g_ptr_array_unref(results);
		return NULL;
	}
	/* a list of tables comes back as av of a{sv} */
	for (i = 0; g_variant_is_container(answer) && i < g_variant_n_children(answer); i++)
	{
		g_autoptr(GVariant) child = g_variant_get_child_value(answer, i);
		g_autoptr(GVariant) entry = g_variant_is_of_type(child, G_VARIANT_TYPE_VARIANT) ? g_variant_get_variant(child)
		                                                                                : g_variant_ref(child);
		gint kind = LAUNCH_ITEM_KIND_GAME;
		LaunchScanResult *result;

		if (!g_variant_is_of_type(entry, G_VARIANT_TYPE_VARDICT) || *member(entry, "ref") == '\0' ||
		    *member(entry, "title") == '\0')
			continue;
		if (*member(entry, "kind") != '\0')
			launch_enum_from_nick(LAUNCH_TYPE_ITEM_KIND, member(entry, "kind"), &kind);
		result = launch_scan_result_new(member(entry, "ref"), member(entry, "title"), (LaunchItemKind)kind);
		if (*member(entry, "description") != '\0')
			result->description = g_strdup(member(entry, "description"));
		if (*member(entry, "icon") != '\0')
			result->icon = g_strdup(member(entry, "icon"));
		g_ptr_array_add(results, result);
	}
	return results;
}

static void
launch_script_provider_importer_init(
	LaunchImporterInterface *iface
){
	iface->scan = script_scan;
}

static void
launch_script_provider_finalize(
	GObject *object
){
	LaunchScriptProvider *self = LAUNCH_SCRIPT_PROVIDER(object);

	g_free(self->id);
	g_free(self->name);
	g_clear_object(&self->plugin);
	g_clear_object(&self->runtime);
	g_main_context_unref(self->context);
	G_OBJECT_CLASS(launch_script_provider_parent_class)->finalize(object);
}

static void
launch_script_provider_class_init(
	LaunchScriptProviderClass *klass
){
	LaunchProviderClass *provider_class = LAUNCH_PROVIDER_CLASS(klass);

	G_OBJECT_CLASS(klass)->finalize = launch_script_provider_finalize;
	provider_class->get_id = script_get_id;
	provider_class->get_name = script_get_name;
	provider_class->build_command = script_build_command;
}

static void
launch_script_provider_init(
	LaunchScriptProvider *self
){
	(void)self;
}

LaunchProvider *
launch_script_provider_new(
	LaunchPlugin        *plugin,
	LaunchPluginRuntime *runtime,
	const gchar         *id,
	const gchar         *name,
	gboolean             can_scan
){
	LaunchScriptProvider *self = g_object_new(LAUNCH_TYPE_SCRIPT_PROVIDER, NULL);

	self->id = g_strdup(id);
	self->name = g_strdup(name);
	self->can_scan = can_scan;
	self->plugin = g_object_ref(plugin);
	self->runtime = g_object_ref(runtime);
	self->context = g_main_context_ref_thread_default();
	return LAUNCH_PROVIDER(self);
}
