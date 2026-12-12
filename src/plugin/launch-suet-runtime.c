/* launch-suet-runtime.c - sandboxed Tallow plugins on the suet VM
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * One TallowSuet per plugin (deps/tallow's libtallow-suet):
 *
 * - sandbox on: file, network, process and environment access are
 *   refused by suet itself; no GIR at all;
 * - a step budget per call (plugins.tallow_max_steps), a heap limit
 *   (plugins.tallow_max_memory_mb) and a call-depth limit;
 * - the `launch` host module (launch-tallow-host.tlw, embedded) whose
 *   extern fns are bound to the C functions below, thin edges over the
 *   shared host API (launch-plugin-host.c) that check the grants.
 *
 * Loading compiles the program and runs nothing; then `fn
 * plugin_register()` (optional) runs once with registration allowed.
 * Hooks are `fn on_HOOK(ev: Event) -> own ?str` (dashes as underscores).
 * For before-launch the answer is lines: "veto REASON", "env KEY=VALUE",
 * "prepend ARG", "append ARG"; for command it is the output.
 */

#ifdef LAUNCH_HAVE_SUET

#include <string.h>
#include <tallow-suet.h>

#include "plugin/launch-plugin-private.h"
#include "launch-tallow-host.h"

#define SUET_MAX_DEPTH (1000)

/* the Event's fields, in its order */
static const gchar * const event_fields[] = {
	"hook", "item_id", "title", "provider", "kind", "tags", "command", "argument", "exit_status", NULL
};

#define LAUNCH_TYPE_SUET_RUNTIME (launch_suet_runtime_get_type ())
G_DECLARE_FINAL_TYPE(LaunchSuetRuntime, launch_suet_runtime, LAUNCH, SUET_RUNTIME, GObject)

struct _LaunchSuetRuntime
{
	GObject       parent_instance;

	TallowSuet   *vm;
	LaunchPlugin *plugin;     /* weak: the manager owns both */
	gint64        max_steps;
	gint64        max_memory;
};

static void launch_suet_runtime_iface_init(LaunchPluginRuntimeInterface *iface);

G_DEFINE_FINAL_TYPE_WITH_CODE(LaunchSuetRuntime, launch_suet_runtime, G_TYPE_OBJECT,
                              G_IMPLEMENT_INTERFACE(LAUNCH_TYPE_PLUGIN_RUNTIME, launch_suet_runtime_iface_init))

/* -- the host functions --------------------------------------------------------- */

static const gchar *
arg_string(
	const GValue *args,
	guint         n_args,
	guint         index
){
	if (index >= n_args || !G_VALUE_HOLDS_STRING(&args[index]) || g_value_get_string(&args[index]) == NULL)
		return "";
	return g_value_get_string(&args[index]);
}

static void
return_string(
	GValue *result,
	gchar  *value
){
	if (value == NULL)
		return;     /* none */
	g_value_init(result, G_TYPE_STRING);
	g_value_take_string(result, value);
}

#define HOST_FN(name) \
	static gboolean name(TallowSuet *vm, const GValue *args, guint n_args, GValue *result, gpointer user_data, \
	                     GError **error)

HOST_FN(host_log)
{
	LaunchSuetRuntime *self = user_data;

	(void)vm;
	(void)result;
	(void)error;
	launch_plugin_host_log(self->plugin, arg_string(args, n_args, 0));
	return TRUE;
}

/* a field of the item payload as text; tags comma-joined */
HOST_FN(host_item_field)
{
	LaunchSuetRuntime *self = user_data;
	g_autoptr(GVariant) item = NULL;
	g_autoptr(GVariant) value = NULL;
	const gchar *field;

	(void)vm;
	(void)error;
	item = launch_plugin_host_item(self->plugin, arg_string(args, n_args, 0));
	if (item == NULL)
		return TRUE;
	g_variant_ref_sink(item);
	field = arg_string(args, n_args, 1);
	value = g_variant_lookup_value(item, field, NULL);
	if (value == NULL)
		return TRUE;
	if (g_variant_is_of_type(value, G_VARIANT_TYPE_STRING))
		return_string(result, g_variant_dup_string(value, NULL));
	else if (g_variant_is_of_type(value, G_VARIANT_TYPE_STRING_ARRAY))
	{
		g_autofree const gchar **strv = g_variant_get_strv(value, NULL);

		return_string(result, g_strjoinv(",", (gchar **)strv));
	}
	else
		return_string(result, g_variant_print(value, FALSE));
	return TRUE;
}

HOST_FN(host_find)
{
	LaunchSuetRuntime *self = user_data;
	g_auto(GStrv) ids = NULL;

	(void)vm;
	(void)error;
	ids = launch_plugin_host_find(self->plugin, arg_string(args, n_args, 0));
	return_string(result, g_strjoinv("\n", ids));
	return TRUE;
}

HOST_FN(host_tag)
{
	LaunchSuetRuntime *self = user_data;

	(void)vm;
	(void)result;
	return launch_plugin_host_tag(self->plugin, arg_string(args, n_args, 0), arg_string(args, n_args, 1), TRUE, error);
}

HOST_FN(host_untag)
{
	LaunchSuetRuntime *self = user_data;

	(void)vm;
	(void)result;
	return launch_plugin_host_tag(self->plugin, arg_string(args, n_args, 0), arg_string(args, n_args, 1), FALSE, error);
}

HOST_FN(host_note)
{
	LaunchSuetRuntime *self = user_data;

	(void)vm;
	(void)result;
	return launch_plugin_host_note(self->plugin, arg_string(args, n_args, 0), arg_string(args, n_args, 1), error);
}

HOST_FN(host_set_metadata)
{
	LaunchSuetRuntime *self = user_data;

	(void)vm;
	(void)result;
	return launch_plugin_host_set_metadata(self->plugin, arg_string(args, n_args, 0), arg_string(args, n_args, 1),
	                                       arg_string(args, n_args, 2), error);
}

HOST_FN(host_launch_item)
{
	LaunchSuetRuntime *self = user_data;

	(void)vm;
	(void)result;
	return launch_plugin_host_launch(self->plugin, arg_string(args, n_args, 0), NULL, error);
}

HOST_FN(host_setting)
{
	LaunchSuetRuntime *self = user_data;

	(void)vm;
	(void)error;
	return_string(result, g_strdup(launch_plugin_get_setting(self->plugin, arg_string(args, n_args, 0))));
	return TRUE;
}

HOST_FN(host_storage_get)
{
	LaunchSuetRuntime *self = user_data;

	(void)vm;
	(void)error;
	return_string(result, launch_plugin_storage_get(self->plugin, arg_string(args, n_args, 0)));
	return TRUE;
}

HOST_FN(host_storage_set)
{
	LaunchSuetRuntime *self = user_data;

	(void)vm;
	(void)result;
	return launch_plugin_storage_set(self->plugin, arg_string(args, n_args, 0), arg_string(args, n_args, 1), error);
}

HOST_FN(host_register_command)
{
	LaunchSuetRuntime *self = user_data;

	(void)vm;
	(void)result;
	return launch_plugin_register_command(self->plugin, arg_string(args, n_args, 0), arg_string(args, n_args, 1), error);
}

static const struct { const gchar *symbol; TallowSuetHostFunc func; } host_functions[] = {
	{ "launch_tlw_log", host_log },
	{ "launch_tlw_item_field", host_item_field },
	{ "launch_tlw_find", host_find },
	{ "launch_tlw_tag", host_tag },
	{ "launch_tlw_untag", host_untag },
	{ "launch_tlw_note", host_note },
	{ "launch_tlw_set_metadata", host_set_metadata },
	{ "launch_tlw_launch_item", host_launch_item },
	{ "launch_tlw_setting", host_setting },
	{ "launch_tlw_storage_get", host_storage_get },
	{ "launch_tlw_storage_set", host_storage_set },
	{ "launch_tlw_register_command", host_register_command },
};

/* -- the runtime ------------------------------------------------------------------- */

static gchar *
std_dir(
	void
){
	g_autofree gchar *installed = g_build_filename(LAUNCH_DATADIR, "tallow-std", NULL);

	if (g_file_test(installed, G_FILE_TEST_IS_DIR))
		return g_steal_pointer(&installed);
	return g_strdup(LAUNCH_TALLOW_DEV_STD_DIR);
}

/* a suet failure as a plugin error; the host's own errors keep their code */
static void
wrap_error(
	GError       **error,
	GError        *local,
	LaunchPlugin  *plugin,
	const gchar   *what
){
	if (local != NULL && local->domain == LAUNCH_ERROR)
		g_set_error(error, LAUNCH_ERROR, local->code, "%s: %s: %s", launch_plugin_get_id(plugin), what, local->message);
	else
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_PLUGIN, "%s: %s: %s", launch_plugin_get_id(plugin), what,
		            local != NULL ? local->message : "failed");
}

static void
suet_runtime_unload(
	LaunchPluginRuntime *runtime
){
	LaunchSuetRuntime *self = LAUNCH_SUET_RUNTIME(runtime);

	g_clear_object(&self->vm);
}

static gboolean
suet_runtime_load(
	LaunchPluginRuntime  *runtime,
	LaunchPlugin         *plugin,
	GError              **error
){
	LaunchSuetRuntime *self = LAUNCH_SUET_RUNTIME(runtime);
	g_autoptr(GError) local = NULL;
	g_autofree gchar *source = NULL;
	g_autofree gchar *std = NULL;
	gsize length;
	guint i;
	gboolean ok;

	self->plugin = plugin;
	if (!g_file_get_contents(launch_plugin_get_entry_path(plugin), &source, &length, &local))
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_PLUGIN, "%s: %s", launch_plugin_get_id(plugin), local->message);
		return FALSE;
	}
	if (length > LAUNCH_PLUGIN_MAX_SOURCE || memchr(source, '\0', length) != NULL ||
	    !g_utf8_validate(source, (gssize)length, NULL))
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_PLUGIN, "%s: the entry is not a Tallow text file",
		            launch_plugin_get_id(plugin));
		return FALSE;
	}

	/* the VM: sandboxed, no GIR, budgets, nothing granted to Tallow itself */
	self->vm = tallow_suet_new();
	std = std_dir();
	tallow_suet_set_std_dir(self->vm, std);
	tallow_suet_set_sandbox(self->vm, TRUE);
	tallow_suet_set_restrict_gir(self->vm, TRUE);
	tallow_suet_set_max_steps(self->vm, self->max_steps);
	tallow_suet_set_max_memory(self->vm, self->max_memory);
	tallow_suet_set_max_depth(self->vm, SUET_MAX_DEPTH);
	tallow_suet_add_module_source(self->vm, "launch", launch_tallow_host_source);
	for (i = 0; i < G_N_ELEMENTS(host_functions); i++)
		tallow_suet_add_host_function(self->vm, host_functions[i].symbol, host_functions[i].func, self, NULL);

	if (!tallow_suet_load_source(self->vm, launch_plugin_get_entry_path(plugin), source, &local))
	{
		wrap_error(error, local, plugin, "load");
		suet_runtime_unload(runtime);
		return FALSE;
	}
	ok = TRUE;
	if (tallow_suet_has_function(self->vm, "plugin_register"))
	{
		launch_plugin_set_registering(plugin, TRUE);
		ok = tallow_suet_call(self->vm, "plugin_register", NULL, 0, NULL, &local);
		launch_plugin_set_registering(plugin, FALSE);
		if (!ok)
		{
			wrap_error(error, local, plugin, "plugin_register()");
			suet_runtime_unload(runtime);
		}
	}
	return ok;
}

/* the payload as the Event struct's GVariant form: every field a string */
static GVariant *
event_from_payload(
	const gchar *hook,
	GVariant    *payload
){
	GVariantDict out;
	guint i;

	g_variant_dict_init(&out, NULL);
	for (i = 0; event_fields[i] != NULL; i++)
	{
		g_autoptr(GVariant) value = payload != NULL ? g_variant_lookup_value(payload, event_fields[i], NULL) : NULL;
		g_autofree gchar *text = NULL;

		if (g_strcmp0(event_fields[i], "hook") == 0)
			text = g_strdup(hook);
		else if (g_strcmp0(event_fields[i], "item_id") == 0 && value == NULL && payload != NULL)
		{
			/* item payloads carry "id" */
			g_autoptr(GVariant) id = g_variant_lookup_value(payload, "id", G_VARIANT_TYPE_STRING);

			text = id != NULL ? g_variant_dup_string(id, NULL) : NULL;
		}
		else if (value != NULL && g_variant_is_of_type(value, G_VARIANT_TYPE_STRING))
			text = g_variant_dup_string(value, NULL);
		else if (value != NULL && g_variant_is_of_type(value, G_VARIANT_TYPE_STRING_ARRAY))
		{
			g_autofree const gchar **strv = g_variant_get_strv(value, NULL);

			text = g_strjoinv(",", (gchar **)strv);
		}
		else if (value != NULL)
			text = g_variant_print(value, FALSE);
		g_variant_dict_insert_value(&out, event_fields[i], g_variant_new_string(text != NULL ? text : ""));
	}
	return g_variant_dict_end(&out);
}

/* "veto ...", "env K=V", "prepend A", "append A" lines as the a{sv} answer */
static GVariant *
answer_from_lines(
	const gchar *hook,
	const gchar *text
){
	GVariantDict dict;
	g_auto(GStrv) lines = NULL;
	GVariantBuilder env;
	GVariantBuilder prepend;
	GVariantBuilder append;
	guint i;

	g_variant_dict_init(&dict, NULL);
	if (g_strcmp0(hook, LAUNCH_HOOK_BEFORE_LAUNCH) != 0)
	{
		g_variant_dict_insert(&dict, "output", "s", text);
		return g_variant_dict_end(&dict);
	}
	g_variant_builder_init(&env, G_VARIANT_TYPE_VARDICT);
	g_variant_builder_init(&prepend, G_VARIANT_TYPE_STRING_ARRAY);
	g_variant_builder_init(&append, G_VARIANT_TYPE_STRING_ARRAY);
	lines = g_strsplit(text, "\n", -1);
	for (i = 0; lines[i] != NULL; i++)
	{
		gchar *line = g_strstrip(lines[i]);

		if (g_str_has_prefix(line, "veto"))
			g_variant_dict_insert(&dict, "veto", "s", g_strstrip(line + 4));
		else if (g_str_has_prefix(line, "env "))
		{
			g_auto(GStrv) pair = g_strsplit(line + 4, "=", 2);

			if (pair[0] != NULL && pair[1] != NULL)
				g_variant_builder_add(&env, "{sv}", g_strstrip(pair[0]), g_variant_new_string(pair[1]));
		}
		else if (g_str_has_prefix(line, "prepend "))
			g_variant_builder_add(&prepend, "s", line + 8);
		else if (g_str_has_prefix(line, "append "))
			g_variant_builder_add(&append, "s", line + 7);
	}
	g_variant_dict_insert_value(&dict, "env", g_variant_builder_end(&env));
	g_variant_dict_insert_value(&dict, "prepend", g_variant_builder_end(&prepend));
	g_variant_dict_insert_value(&dict, "append", g_variant_builder_end(&append));
	return g_variant_dict_end(&dict);
}

static gboolean
suet_runtime_call_hook(
	LaunchPluginRuntime  *runtime,
	const gchar          *hook,
	GVariant             *payload,
	GVariant            **result,
	GError              **error
){
	LaunchSuetRuntime *self = LAUNCH_SUET_RUNTIME(runtime);
	g_autoptr(GError) local = NULL;
	g_autofree gchar *function = NULL;
	GValue arg = G_VALUE_INIT;
	GValue ret = G_VALUE_INIT;
	gboolean ok;

	if (self->vm == NULL)
	{
		g_set_error_literal(error, LAUNCH_ERROR, LAUNCH_ERROR_PLUGIN, "the plugin is not loaded");
		return FALSE;
	}
	function = g_strconcat("on_", hook, NULL);
	g_strdelimit(function, "-", '_');
	if (!tallow_suet_has_function(self->vm, function))
		return TRUE;
	g_value_init(&arg, G_TYPE_VARIANT);
	g_value_set_variant(&arg, event_from_payload(hook, payload));
	ok = tallow_suet_call(self->vm, function, &arg, 1, &ret, &local);
	g_value_unset(&arg);
	if (!ok)
	{
		wrap_error(error, local, self->plugin, function);
		return FALSE;
	}
	if (result != NULL && G_VALUE_HOLDS_STRING(&ret) && g_value_get_string(&ret) != NULL)
		*result = g_variant_ref_sink(answer_from_lines(hook, g_value_get_string(&ret)));
	if (G_IS_VALUE(&ret))
		g_value_unset(&ret);
	return TRUE;
}

static void
launch_suet_runtime_iface_init(
	LaunchPluginRuntimeInterface *iface
){
	iface->load = suet_runtime_load;
	iface->call_hook = suet_runtime_call_hook;
	iface->unload = suet_runtime_unload;
}

static void
launch_suet_runtime_dispose(
	GObject *object
){
	suet_runtime_unload(LAUNCH_PLUGIN_RUNTIME(object));
	G_OBJECT_CLASS(launch_suet_runtime_parent_class)->dispose(object);
}

static void
launch_suet_runtime_class_init(
	LaunchSuetRuntimeClass *klass
){
	G_OBJECT_CLASS(klass)->dispose = launch_suet_runtime_dispose;
}

static void
launch_suet_runtime_init(
	LaunchSuetRuntime *self
){
	self->max_steps = 10000000;
	self->max_memory = (gint64)64 * 1024 * 1024;
}

LaunchPluginRuntime *
launch_suet_runtime_new(
	LaunchConfig *config
){
	LaunchSuetRuntime *self = g_object_new(LAUNCH_TYPE_SUET_RUNTIME, NULL);

	if (config != NULL)
	{
		self->max_steps = MAX(config->plugins.tallow_max_steps, 1000);
		self->max_memory = (gint64)MAX(config->plugins.tallow_max_memory_mb, 1) * 1024 * 1024;
	}
	return LAUNCH_PLUGIN_RUNTIME(self);
}

#endif /* LAUNCH_HAVE_SUET */
