/* launch-service.c - launching, stopping and scanning
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#include <signal.h>
#include <string.h>
#include "librelaunch.h"
#include "launch/launch-session-private.h"
#include "model/launch-model-private.h"

/**
 * LaunchService:
 *
 * The operation layer: launching an item with a profile, stopping a
 * session, scanning providers.  Every frontend (GTK, CLI, control socket,
 * MCP, keymap commands, plugins) launches through
 * launch_service_launch(), so the command pipeline, session tracking and
 * history are the same whoever asks.
 *
 * The pipeline, innermost first:
 *
 * 1. the base command: the profile's command line if it has one, else the
 *    provider's; or, with a "via" item, that item's command plus this
 *    item's file (an emulator plus a ROM);
 * 2. the profile's extra arguments, environment and working directory;
 * 3. the runner for Windows programs (`wine`, `proton:NAME`, `umu`; the
 *    wine provider's items, and any command whose program is a .exe,
 *    default to `providers.wine.default_runner`),
 *    with the item's own prefix;
 * 3b. GPU selection (`dgpu`);
 * 4. wrappers, the first in the list outermost (`gamemode`, `mangohud`,
 *    `gamescope ...`, any prefix command);
 * 5. the sandbox (`nonet`, `firejail`, ...);
 * 6. the pre-launch shell command, run in the same process just before
 *    the program replaces it;
 * 7. with systemd, `systemd-run --user --scope`, so the whole process tree
 *    is one unit that can be stopped and accounted.
 *
 * Providers that hand the program to another process (Steam, Lutris)
 * give a pattern (launch_provider_get_external_match()); the session
 * then follows the processes whose command line contains it, ending when
 * the last one exits, rather than the launcher.
 */
struct _LaunchService
{
	GObject                 parent_instance;

	LaunchConfig           *config;
	LaunchLibrary          *library;
	LaunchProviderRegistry *providers;
	GListStore             *sessions;      /* running LaunchSession */
	gboolean                uses_scopes;
	LaunchMetadataFetcher  *metadata;
	GQueue                  auto_fetch;    /* item ids waiting for metadata.auto_fetch */
	gboolean                auto_fetching;
	gulong                  item_added_id;
	GCancellable           *cancellable;   /* cancelled on dispose */
	GPtrArray              *launch_hooks;  /* LaunchHook, in order */
	GPtrArray              *monitors;      /* GFileMonitor while watching */
	GHashTable             *pending_scans; /* provider id -> timeout source id */
};

typedef struct
{
	LaunchServiceLaunchHook  func;
	gpointer                 user_data;
	GDestroyNotify           destroy;
} LaunchHook;

static void
launch_hook_free(
	gpointer data
){
	LaunchHook *hook = data;

	if (hook->destroy != NULL)
		hook->destroy(hook->user_data);
	g_free(hook);
}

G_DEFINE_FINAL_TYPE(LaunchService, launch_service, G_TYPE_OBJECT)

enum
{
	SIGNAL_SESSION_STARTED,
	SIGNAL_SESSION_ENDED,
	SIGNAL_METADATA_FETCHED,
	SIGNAL_SCAN_FINISHED,
	N_SIGNALS
};

static guint signals[N_SIGNALS];

/* a Windows program (an itch.io or Heroic sideloaded .exe) needs a runner too */
static gboolean
is_windows_program(
	const gchar *program
){
	g_autofree gchar *lower = program != NULL ? g_ascii_strdown(program, -1) : NULL;

	return lower != NULL && (g_str_has_suffix(lower, ".exe") || g_str_has_suffix(lower, ".bat") ||
	                         g_str_has_suffix(lower, ".msi"));
}

static LaunchProvider *profile_provider(LaunchService *self, LaunchItem *item, LaunchProfile *profile,
                                        LaunchItem **target);

/* how deep "via" items may chain (a ROM through an emulator through ...) */
#define MAX_VIA_DEPTH (4)

static void
launch_service_dispose(
	GObject *object
){
	LaunchService *self;

	self = LAUNCH_SERVICE(object);
	/* running sessions keep running: closing a window never kills a game */
	if (self->cancellable != NULL)
		g_cancellable_cancel(self->cancellable);
	g_clear_object(&self->cancellable);
	if (self->item_added_id != 0 && self->library != NULL)
		g_signal_handler_disconnect(self->library, self->item_added_id);
	self->item_added_id = 0;
	g_queue_clear_full(&self->auto_fetch, g_free);
	g_clear_object(&self->metadata);
	g_clear_pointer(&self->launch_hooks, g_ptr_array_unref);
	launch_service_set_watching(self, FALSE);
	g_clear_object(&self->sessions);
	g_clear_object(&self->providers);
	g_clear_object(&self->library);
	g_clear_object(&self->config);
	G_OBJECT_CLASS(launch_service_parent_class)->dispose(object);
}

static void
launch_service_class_init(
	LaunchServiceClass *klass
){
	G_OBJECT_CLASS(klass)->dispose = launch_service_dispose;

	/**
	 * LaunchService::session-started:
	 * @self: the service
	 * @session: the new session
	 *
	 * Emitted after a launch spawned its process.
	 */
	signals[SIGNAL_SESSION_STARTED] = g_signal_new("session-started", G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_LAST,
	                                               0, NULL, NULL, NULL, G_TYPE_NONE, 1, LAUNCH_TYPE_SESSION);
	/**
	 * LaunchService::session-ended:
	 * @self: the service
	 * @session: the session, now exited
	 *
	 * Emitted after a session's process exited and its playtime was
	 * recorded.
	 */
	signals[SIGNAL_SESSION_ENDED] = g_signal_new("session-ended", G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_LAST,
	                                             0, NULL, NULL, NULL, G_TYPE_NONE, 1, LAUNCH_TYPE_SESSION);
	/**
	 * LaunchService::metadata-fetched:
	 * @self: the service
	 * @item: the item
	 * @changes: how many things changed in the library
	 *
	 * Emitted after launch_service_fetch_metadata_async() applied what the
	 * sources found (also for automatic fetches).
	 */
	/**
	 * LaunchService::scan-finished:
	 * @self: the service
	 * @provider: (nullable): the provider scanned, %NULL for all
	 * @added: new items
	 * @updated: updated items
	 *
	 * Emitted after a scan merged its results into the library.
	 */
	signals[SIGNAL_SCAN_FINISHED] = g_signal_new("scan-finished", G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_LAST, 0, NULL,
	                                             NULL, NULL, G_TYPE_NONE, 3, G_TYPE_STRING, G_TYPE_UINT, G_TYPE_UINT);
	signals[SIGNAL_METADATA_FETCHED] = g_signal_new("metadata-fetched", G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_LAST,
	                                                0, NULL, NULL, NULL, G_TYPE_NONE, 2, LAUNCH_TYPE_ITEM, G_TYPE_UINT);
}

static void
launch_service_init(
	LaunchService *self
){
	self->sessions = g_list_store_new(LAUNCH_TYPE_SESSION);
	self->providers = launch_provider_registry_new();
}

/* whether a systemd user manager is reachable to run scopes */
static gboolean
detect_scopes(
	LaunchConfig *config
){
	g_autofree gchar *systemd_run = NULL;
	g_autofree gchar *bus = NULL;

	if (!config->launch.systemd_scope)
		return FALSE;
	systemd_run = g_find_program_in_path("systemd-run");
	if (systemd_run == NULL)
		return FALSE;
	bus = g_build_filename(g_get_user_runtime_dir(), "bus", NULL);
	return g_getenv("DBUS_SESSION_BUS_ADDRESS") != NULL || g_file_test(bus, G_FILE_TEST_EXISTS);
}

/* -- metadata ---------------------------------------------------------------- */

typedef struct
{
	gchar    *item_id;
	gboolean  force;
	guint     changes;
	gchar   **warnings;
} MetadataCall;

static void
metadata_call_free(
	gpointer data
){
	MetadataCall *call = data;

	g_free(call->item_id);
	g_strfreev(call->warnings);
	g_free(call);
}

static void
on_metadata_fetched(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	g_autoptr(GTask) task = user_data;
	g_autoptr(LaunchMetadataRecord) record = NULL;
	g_autoptr(GError) error = NULL;
	LaunchService *self = g_task_get_source_object(task);
	MetadataCall *call = g_task_get_task_data(task);
	LaunchItem *item;

	record = launch_metadata_fetcher_fetch_finish(LAUNCH_METADATA_FETCHER(source), result, &call->warnings, &error);
	if (record == NULL)
	{
		g_task_return_error(task, g_steal_pointer(&error));
		return;
	}
	/* the item may have gone while the sources were asked */
	item = launch_library_get_item_by_id(self->library, call->item_id);
	if (item == NULL)
	{
		g_task_return_new_error(task, LAUNCH_ERROR, LAUNCH_ERROR_NOT_FOUND, "the item was removed");
		return;
	}
	call->changes = launch_metadata_apply(self->library, item, record, call->force, &error);
	if (error != NULL)
	{
		g_task_return_error(task, g_steal_pointer(&error));
		return;
	}
	g_signal_emit(self, signals[SIGNAL_METADATA_FETCHED], 0, item, call->changes);
	g_task_return_boolean(task, TRUE);
}

/**
 * launch_service_fetch_metadata_async:
 * @self: a #LaunchService
 * @item: the item
 * @sources: (nullable) (array zero-terminated=1): the sources to ask, in
 *   order; %NULL for `metadata.sources`
 * @force: replace what sources set before (never what you set)
 * @cancellable: (nullable): a #GCancellable
 * @callback: called when done
 * @user_data: data for @callback
 *
 * Asks the metadata sources about @item (on a worker thread), downloads
 * the artwork and applies the result to the library (see
 * launch_metadata_apply()).
 */
void
launch_service_fetch_metadata_async(
	LaunchService        *self,
	LaunchItem           *item,
	const gchar * const  *sources,
	gboolean              force,
	GCancellable         *cancellable,
	GAsyncReadyCallback   callback,
	gpointer              user_data
){
	GTask *task;
	MetadataCall *call;

	g_return_if_fail(LAUNCH_IS_SERVICE(self));
	g_return_if_fail(LAUNCH_IS_ITEM(item));
	task = g_task_new(self, cancellable, callback, user_data);
	g_task_set_source_tag(task, launch_service_fetch_metadata_async);
	call = g_new0(MetadataCall, 1);
	call->item_id = g_strdup(launch_item_get_id(item));
	call->force = force;
	g_task_set_task_data(task, call, metadata_call_free);
	launch_metadata_fetcher_fetch_async(self->metadata, item, sources, cancellable, on_metadata_fetched, task);
}

/**
 * launch_service_fetch_metadata_finish:
 * @self: a #LaunchService
 * @result: the result
 * @changes: (out) (optional): how many things changed
 * @warnings: (out) (optional) (transfer full) (array zero-terminated=1):
 *   problems with single sources
 * @error: return location for a #GError
 *
 * Returns: %TRUE when the sources were asked and the result applied
 */
gboolean
launch_service_fetch_metadata_finish(
	LaunchService   *self,
	GAsyncResult    *result,
	guint           *changes,
	gchar         ***warnings,
	GError         **error
){
	MetadataCall *call;

	g_return_val_if_fail(g_task_is_valid(result, self), FALSE);
	call = g_task_get_task_data(G_TASK(result));
	if (changes != NULL)
		*changes = call->changes;
	if (warnings != NULL)
		*warnings = call->warnings != NULL ? g_strdupv(call->warnings) : g_new0(gchar *, 1);
	return g_task_propagate_boolean(G_TASK(result), error);
}

static void auto_fetch_next(LaunchService *self);

static void
on_auto_fetched(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	g_autoptr(GError) error = NULL;
	LaunchService *self = LAUNCH_SERVICE(source);

	(void)user_data;
	if (!launch_service_fetch_metadata_finish(self, result, NULL, NULL, &error) &&
	    !g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
		g_debug("automatic metadata fetch: %s", error->message);
	self->auto_fetching = FALSE;
	if (!g_cancellable_is_cancelled(self->cancellable))
		auto_fetch_next(self);
	g_object_unref(self);
}

/* one automatic fetch at a time, so a big scan does not flood the sources */
static void
auto_fetch_next(
	LaunchService *self
){
	g_autofree gchar *id = NULL;
	LaunchItem *item;

	while (!self->auto_fetching && (id = g_queue_pop_head(&self->auto_fetch)) != NULL)
	{
		item = launch_library_get_item_by_id(self->library, id);
		g_clear_pointer(&id, g_free);
		if (item == NULL)
			continue;
		self->auto_fetching = TRUE;
		launch_service_fetch_metadata_async(self, item, NULL, FALSE, self->cancellable, on_auto_fetched,
		                                    g_object_ref(self));
	}
}

/* metadata.auto_fetch: newly added items get their metadata */
static void
on_item_added(
	LaunchLibrary *library,
	LaunchItem    *item,
	gpointer       user_data
){
	LaunchService *self = user_data;

	(void)library;
	if (!self->config->metadata.enabled || !self->config->metadata.auto_fetch)
		return;
	g_queue_push_tail(&self->auto_fetch, g_strdup(launch_item_get_id(item)));
	auto_fetch_next(self);
}

/**
 * launch_service_new:
 * @config: the configuration
 * @library: the library launches are recorded in
 *
 * A service with the built-in providers registered.
 *
 * Returns: (transfer full): the service
 */
LaunchService *
launch_service_new(
	LaunchConfig  *config,
	LaunchLibrary *library
){
	LaunchService *self;

	g_return_val_if_fail(LAUNCH_IS_CONFIG(config), NULL);
	g_return_val_if_fail(LAUNCH_IS_LIBRARY(library), NULL);

	self = g_object_new(LAUNCH_TYPE_SERVICE, NULL);
	self->config = g_object_ref(config);
	self->library = g_object_ref(library);
	self->uses_scopes = detect_scopes(config);
	launch_provider_registry_add_builtins(self->providers, config);
	self->metadata = launch_metadata_fetcher_new(config);
	self->cancellable = g_cancellable_new();
	g_queue_init(&self->auto_fetch);
	self->item_added_id = g_signal_connect(library, "item-added", G_CALLBACK(on_item_added), self);
	return self;
}

/* -- library.watch --------------------------------------------------------- */

/* how long changes must settle before the rescan */
#define WATCH_SETTLE_SECONDS (3)

static void
on_watch_scanned(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	g_autoptr(GError) error = NULL;

	(void)user_data;
	if (!launch_service_scan_finish(LAUNCH_SERVICE(source), result, NULL, NULL, &error) &&
	    !g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
		g_debug("watch: rescan failed: %s", error->message);
}

typedef struct
{
	LaunchService *service;   /* weak through the pending table */
	gchar         *provider;
} SettleData;

static void
settle_data_free(
	gpointer data
){
	SettleData *settle = data;

	g_free(settle->provider);
	g_free(settle);
}

static gboolean
on_settled(
	gpointer user_data
){
	SettleData *settle = user_data;
	LaunchService *self = settle->service;

	g_hash_table_remove(self->pending_scans, settle->provider);
	g_debug("watch: %s changed, rescanning", settle->provider);
	launch_service_scan_async(self, settle->provider, self->cancellable, on_watch_scanned, NULL);
	return G_SOURCE_REMOVE;
}

static void
on_watched_change(
	GFileMonitor      *monitor,
	GFile             *file,
	GFile             *other,
	GFileMonitorEvent  event,
	gpointer           user_data
){
	LaunchService *self = user_data;
	const gchar *provider = g_object_get_data(G_OBJECT(monitor), "launch-provider");
	SettleData *settle;
	guint id;

	(void)file;
	(void)other;
	if (event == G_FILE_MONITOR_EVENT_ATTRIBUTE_CHANGED || event == G_FILE_MONITOR_EVENT_PRE_UNMOUNT)
		return;
	/* restart the settle timer for this provider */
	id = GPOINTER_TO_UINT(g_hash_table_lookup(self->pending_scans, provider));
	if (id != 0)
		g_source_remove(id);
	settle = g_new0(SettleData, 1);
	settle->service = self;
	settle->provider = g_strdup(provider);
	id = g_timeout_add_seconds_full(G_PRIORITY_DEFAULT, WATCH_SETTLE_SECONDS, on_settled, settle, settle_data_free);
	g_hash_table_replace(self->pending_scans, g_strdup(provider), GUINT_TO_POINTER(id));
}

/**
 * launch_service_set_watching:
 * @self: a #LaunchService
 * @watching: watch or stop
 *
 * With @watching, follows the directories and files every enabled
 * importer names (launch_importer_get_watch_paths()) and rescans that
 * provider a few seconds after they change: new ROMs, AppImages or Steam
 * installs appear on their own.  The primary instance does this when
 * `library.watch` is on.  Watching again rebuilds the watches.
 */
void
launch_service_set_watching(
	LaunchService *self,
	gboolean       watching
){
	GListModel *providers;
	guint i;

	g_return_if_fail(LAUNCH_IS_SERVICE(self));
	if (self->pending_scans != NULL)
	{
		GHashTableIter iter;
		gpointer id;

		g_hash_table_iter_init(&iter, self->pending_scans);
		while (g_hash_table_iter_next(&iter, NULL, &id))
			g_source_remove(GPOINTER_TO_UINT(id));
		g_clear_pointer(&self->pending_scans, g_hash_table_unref);
	}
	if (self->monitors != NULL)
	{
		for (i = 0; i < self->monitors->len; i++)
		{
			GFileMonitor *monitor = g_ptr_array_index(self->monitors, i);

			g_signal_handlers_disconnect_by_data(monitor, self);
			g_file_monitor_cancel(monitor);
		}
		g_clear_pointer(&self->monitors, g_ptr_array_unref);
	}
	if (!watching || self->providers == NULL)
		return;

	self->monitors = g_ptr_array_new_with_free_func(g_object_unref);
	self->pending_scans = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	providers = launch_provider_registry_list(self->providers);
	for (i = 0; i < g_list_model_get_n_items(providers); i++)
	{
		g_autoptr(LaunchProvider) provider = g_list_model_get_item(providers, i);
		g_auto(GStrv) paths = NULL;
		guint j;

		if (!LAUNCH_IS_IMPORTER(provider) || !launch_service_is_provider_enabled(self, launch_provider_get_id(provider)))
			continue;
		paths = launch_importer_get_watch_paths(LAUNCH_IMPORTER(provider));
		for (j = 0; paths != NULL && paths[j] != NULL; j++)
		{
			g_autoptr(GFile) file = g_file_new_for_path(paths[j]);
			GFileMonitor *monitor;

			if (!g_file_test(paths[j], G_FILE_TEST_EXISTS))
				continue;
			monitor = g_file_test(paths[j], G_FILE_TEST_IS_DIR)
			          ? g_file_monitor_directory(file, G_FILE_MONITOR_WATCH_MOVES, NULL, NULL)
			          : g_file_monitor_file(file, G_FILE_MONITOR_NONE, NULL, NULL);
			if (monitor == NULL)
				continue;
			g_object_set_data_full(G_OBJECT(monitor), "launch-provider", g_strdup(launch_provider_get_id(provider)),
			                       g_free);
			g_signal_connect(monitor, "changed", G_CALLBACK(on_watched_change), self);
			g_ptr_array_add(self->monitors, monitor);
		}
	}
}

/**
 * launch_service_get_watching:
 * @self: a #LaunchService
 *
 * Returns: whether the service watches its importers' paths
 */
gboolean
launch_service_get_watching(
	LaunchService *self
){
	g_return_val_if_fail(LAUNCH_IS_SERVICE(self), FALSE);
	return self->monitors != NULL;
}

/**
 * launch_service_resolve_icon:
 * @self: a #LaunchService
 * @item: an item
 *
 * Asks the item's provider for an icon (a desktop entry's, a flatpak's, a
 * Windows program's own).
 *
 * Returns: (transfer full) (nullable): an icon name or image path
 */
gchar *
launch_service_resolve_icon(
	LaunchService *self,
	LaunchItem    *item
){
	g_autoptr(LaunchItem) target = NULL;
	LaunchProvider *provider;

	g_return_val_if_fail(LAUNCH_IS_SERVICE(self), NULL);
	g_return_val_if_fail(LAUNCH_IS_ITEM(item), NULL);
	provider = profile_provider(self, item, NULL, &target);
	return provider != NULL ? launch_provider_resolve_icon(provider, target) : NULL;
}

/**
 * launch_service_add_item:
 * @self: a #LaunchService
 * @item: a new item
 * @error: return location for a #GError
 *
 * Adds @item to the library with the provider's icon when it has none
 * (recorded as the provider's, not as your choice).
 *
 * Returns: %TRUE when added
 */
gboolean
launch_service_add_item(
	LaunchService  *self,
	LaunchItem     *item,
	GError        **error
){
	g_return_val_if_fail(LAUNCH_IS_SERVICE(self), FALSE);
	g_return_val_if_fail(LAUNCH_IS_ITEM(item), FALSE);
	if (*launch_item_get_icon(item) == '\0')
	{
		g_autofree gchar *icon = launch_service_resolve_icon(self, item);

		if (icon != NULL)
			launch_item_apply_scanned(item, NULL, launch_item_get_kind(item), icon, NULL);
	}
	return launch_library_add_item(self->library, item, NULL, error);
}

/**
 * launch_service_add_launch_hook:
 * @self: a #LaunchService
 * @func: (scope notified) (closure user_data) (destroy destroy): called
 *   with every command about to run, after the pipeline (before the
 *   systemd scope); it may change the command, or refuse the launch by
 *   returning %FALSE with an error
 * @user_data: data for @func
 * @destroy: (nullable): frees @user_data
 *
 * The plugin manager uses this for the before-launch hook.
 */
void
launch_service_add_launch_hook(
	LaunchService           *self,
	LaunchServiceLaunchHook  func,
	gpointer                 user_data,
	GDestroyNotify           destroy
){
	LaunchHook *hook;

	g_return_if_fail(LAUNCH_IS_SERVICE(self));
	g_return_if_fail(func != NULL);
	if (self->launch_hooks == NULL)
		self->launch_hooks = g_ptr_array_new_with_free_func(launch_hook_free);
	hook = g_new0(LaunchHook, 1);
	hook->func = func;
	hook->user_data = user_data;
	hook->destroy = destroy;
	g_ptr_array_add(self->launch_hooks, hook);
}

/**
 * launch_service_remove_launch_hook:
 * @self: a #LaunchService
 * @func: (scope forever): a hook added with launch_service_add_launch_hook()
 * @user_data: the data it was added with
 *
 * Removes the hook (its destroy notify runs), so its owner can go away.
 */
void
launch_service_remove_launch_hook(
	LaunchService           *self,
	LaunchServiceLaunchHook  func,
	gpointer                 user_data
){
	guint i;

	g_return_if_fail(LAUNCH_IS_SERVICE(self));
	for (i = 0; self->launch_hooks != NULL && i < self->launch_hooks->len;)
	{
		LaunchHook *hook = g_ptr_array_index(self->launch_hooks, i);

		if (hook->func == func && hook->user_data == user_data)
			g_ptr_array_remove_index(self->launch_hooks, i);
		else
			i++;
	}
}

/**
 * launch_service_get_metadata:
 * @self: a #LaunchService
 *
 * Returns: (transfer none): the metadata fetcher (plugins add sources)
 */
LaunchMetadataFetcher *
launch_service_get_metadata(
	LaunchService *self
){
	g_return_val_if_fail(LAUNCH_IS_SERVICE(self), NULL);
	return self->metadata;
}

/**
 * launch_service_get_library:
 * @self: a #LaunchService
 *
 * Returns: (transfer none): the library it launches from
 */
LaunchLibrary *
launch_service_get_library(
	LaunchService *self
){
	g_return_val_if_fail(LAUNCH_IS_SERVICE(self), NULL);
	return self->library;
}

/**
 * launch_service_get_providers:
 * @self: a #LaunchService
 *
 * Returns: (transfer none): the provider registry (plugins add theirs)
 */
LaunchProviderRegistry *
launch_service_get_providers(
	LaunchService *self
){
	g_return_val_if_fail(LAUNCH_IS_SERVICE(self), NULL);
	return self->providers;
}

/**
 * launch_service_get_sessions:
 * @self: a #LaunchService
 *
 * Returns: (transfer none): a #GListModel of the running #LaunchSession
 *   objects
 */
GListModel *
launch_service_get_sessions(
	LaunchService *self
){
	g_return_val_if_fail(LAUNCH_IS_SERVICE(self), NULL);
	return G_LIST_MODEL(self->sessions);
}

/**
 * launch_service_find_session:
 * @self: a #LaunchService
 * @item_id: an item id
 *
 * Returns: (transfer none) (nullable): a running session of the item
 */
LaunchSession *
launch_service_find_session(
	LaunchService *self,
	const gchar   *item_id
){
	guint i;
	guint n;

	g_return_val_if_fail(LAUNCH_IS_SERVICE(self), NULL);

	n = g_list_model_get_n_items(G_LIST_MODEL(self->sessions));
	for (i = 0; i < n; i++)
	{
		g_autoptr(LaunchSession) session = g_list_model_get_item(G_LIST_MODEL(self->sessions), i);

		if (g_strcmp0(launch_item_get_id(launch_session_get_item(session)), item_id) == 0)
			return session;
	}
	return NULL;
}

/**
 * launch_service_get_uses_scopes:
 * @self: a #LaunchService
 *
 * Returns: whether launches run in systemd user scopes
 */
gboolean
launch_service_get_uses_scopes(
	LaunchService *self
){
	g_return_val_if_fail(LAUNCH_IS_SERVICE(self), FALSE);
	return self->uses_scopes;
}

/**
 * launch_service_set_uses_scopes:
 * @self: a #LaunchService
 * @uses_scopes: whether to run launches in systemd user scopes
 *
 * Overrides the detection (`launch.systemd_scope` and a reachable user
 * manager).  Turning scopes on without a user manager makes every launch
 * fail; tests turn them off.
 */
void
launch_service_set_uses_scopes(
	LaunchService *self,
	gboolean       uses_scopes
){
	g_return_if_fail(LAUNCH_IS_SERVICE(self));
	self->uses_scopes = uses_scopes;
}

/**
 * launch_service_is_provider_enabled:
 * @self: a #LaunchService
 * @provider_id: a provider id
 *
 * Returns: whether scans include the provider (`providers.NAME.enabled`
 *   for built-ins, `media.disabled` for media-server backends; plugin
 *   providers are always enabled)
 */
gboolean
launch_service_is_provider_enabled(
	LaunchService *self,
	const gchar   *provider_id
){
	LaunchConfigProviders *p;

	g_return_val_if_fail(LAUNCH_IS_SERVICE(self), FALSE);

	p = &self->config->providers;
	if (g_strcmp0(provider_id, LAUNCH_PROVIDER_PATH) == 0)
		return p->path_enabled;
	if (g_strcmp0(provider_id, LAUNCH_PROVIDER_SYSTEM) == 0)
		return p->system_enabled;
	if (g_strcmp0(provider_id, LAUNCH_PROVIDER_FLATPAK) == 0)
		return p->flatpak_enabled;
	if (g_strcmp0(provider_id, LAUNCH_PROVIDER_APPIMAGE) == 0)
		return p->appimage_enabled;
	if (g_strcmp0(provider_id, "source") == 0)
		return p->source_enabled;
	if (g_strcmp0(provider_id, "steam") == 0)
		return p->steam_enabled;
	if (g_strcmp0(provider_id, "lutris") == 0)
		return p->lutris_enabled;
	if (g_strcmp0(provider_id, "emulator") == 0)
		return p->emulator_enabled;
	if (g_strcmp0(provider_id, "wine") == 0)
		return p->wine_enabled;
	if (g_strcmp0(provider_id, LAUNCH_PROVIDER_HEROIC) == 0)
		return p->heroic_enabled;
	if (g_strcmp0(provider_id, LAUNCH_PROVIDER_ITCH) == 0)
		return p->itch_enabled;
	if (g_strcmp0(provider_id, LAUNCH_PROVIDER_BOTTLES) == 0)
		return p->bottles_enabled;
	/* media-server backends: `media.disabled` names the ones turned off */
	if (provider_id != NULL && self->config->media.disabled != NULL &&
	    g_strv_contains((const gchar * const *)self->config->media.disabled, provider_id))
		return FALSE;
	return TRUE;
}

/* -- wrappers ---------------------------------------------------------------- */

/**
 * launch_wrapper_to_argv:
 * @wrapper: a wrapper as written in a profile
 * @error: return location for a #GError
 *
 * Expands one wrapper into the arguments put before the program.  Known
 * names get their conventional form: `gamemode` becomes `gamemoderun`,
 * `mangohud` stays `mangohud`, `gamescope ARGS` becomes `gamescope ARGS
 * --` (the separator is added when missing).  Anything else is a prefix
 * command split with shell quoting rules (`prime-run`, `strangle 60`).
 *
 * Returns: (transfer full) (array zero-terminated=1) (nullable): the
 *   prefix
 */
gchar **
launch_wrapper_to_argv(
	const gchar  *wrapper,
	GError      **error
){
	g_auto(GStrv) words = NULL;
	g_autoptr(GError) local = NULL;
	GPtrArray *out;
	guint i;
	guint n;

	if (wrapper == NULL || !g_shell_parse_argv(wrapper, NULL, &words, &local))
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID, "wrapper \"%s\" does not parse: %s",
		            wrapper != NULL ? wrapper : "", local != NULL ? local->message : "empty");
		return NULL;
	}
	out = g_ptr_array_new();
	n = g_strv_length(words);
	if (g_strcmp0(words[0], "gamemode") == 0 && n == 1)
		g_ptr_array_add(out, g_strdup("gamemoderun"));
	else
	{
		for (i = 0; i < n; i++)
			g_ptr_array_add(out, g_strdup(words[i]));
		/* gamescope takes the program after "--" */
		if (g_strcmp0(words[0], "gamescope") == 0 && g_strcmp0(words[n - 1], "--") != 0)
			g_ptr_array_add(out, g_strdup("--"));
	}
	g_ptr_array_add(out, NULL);
	return (gchar **)g_ptr_array_free(out, FALSE);
}

/* the prefix of a sandbox setting; NULL with @error for unknown ones */
static gchar **
sandbox_to_argv(
	const gchar  *sandbox,
	GError      **error
){
	const gchar *nonet[] = { "bwrap", "--dev-bind", "/", "/", "--unshare-net", "--die-with-parent", "--", NULL };
	const gchar *firejail[] = { "firejail", "--quiet", NULL };
	const gchar *firejail_nonet[] = { "firejail", "--quiet", "--net=none", NULL };
	g_auto(GStrv) extra = NULL;
	GPtrArray *out;
	guint i;

	if (g_strcmp0(sandbox, "nonet") == 0)
		return g_strdupv((gchar **)nonet);
	if (g_strcmp0(sandbox, "firejail") == 0)
		return g_strdupv((gchar **)firejail);
	if (g_strcmp0(sandbox, "firejail-nonet") == 0)
		return g_strdupv((gchar **)firejail_nonet);

	/* "bwrap:ARGS" / "firejail:ARGS": the tool with your own arguments */
	if (g_str_has_prefix(sandbox, "bwrap:") || g_str_has_prefix(sandbox, "firejail:"))
	{
		const gchar *colon = strchr(sandbox, ':');
		gboolean bwrap = g_str_has_prefix(sandbox, "bwrap:");

		if (!g_shell_parse_argv(colon + 1, NULL, &extra, NULL))
		{
			g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID, "sandbox \"%s\" does not parse", sandbox);
			return NULL;
		}
		out = g_ptr_array_new();
		g_ptr_array_add(out, g_strdup(bwrap ? "bwrap" : "firejail"));
		for (i = 0; extra[i] != NULL; i++)
			g_ptr_array_add(out, g_strdup(extra[i]));
		if (bwrap)
			g_ptr_array_add(out, g_strdup("--"));
		g_ptr_array_add(out, NULL);
		return (gchar **)g_ptr_array_free(out, FALSE);
	}
	if (g_str_has_prefix(sandbox, "podman:"))
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NOT_SUPPORTED,
		            "podman sandboxes are not supported yet; use nonet, firejail or bwrap:ARGS");
		return NULL;
	}
	g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID,
	            "unknown sandbox \"%s\" (nonet, firejail, firejail-nonet, bwrap:ARGS, firejail:ARGS)", sandbox);
	return NULL;
}

/* -- building the command ----------------------------------------------------- */

/*
 * profile_provider:
 *
 * The provider @profile launches through and the item it is given: the
 * item's own, or, for a profile of a merged duplicate (provider data
 * "provider=ID ref=REF"), that provider with a stand-in item carrying
 * its reference.
 */
static LaunchProvider *
profile_provider(
	LaunchService  *self,
	LaunchItem     *item,
	LaunchProfile  *profile,
	LaunchItem    **target
){
	g_autofree gchar *alias_provider = NULL;
	g_autofree gchar *alias_ref = NULL;

	alias_provider = launch_source_get_build_option(profile, "provider");
	alias_ref = launch_source_get_build_option(profile, "ref");
	if (alias_provider != NULL && alias_ref != NULL)
	{
		*target = launch_item_new(launch_item_get_title(item), launch_item_get_kind(item), alias_provider, alias_ref);
		return launch_provider_registry_lookup(self->providers, alias_provider);
	}
	*target = g_object_ref(item);
	return launch_provider_registry_lookup(self->providers, launch_item_get_provider(item));
}

/*
 * base_command:
 *
 * Steps 1-2 of the pipeline for @item/@profile: the program and the
 * profile's arguments, environment and directory.  Recurses through
 * "via" items.
 */
static LaunchCommand *
base_command(
	LaunchService  *self,
	LaunchItem     *item,
	LaunchProfile  *profile,
	guint           depth,
	GError        **error
){
	g_autoptr(LaunchCommand) command = NULL;
	const gchar * const *env;
	const gchar *via;
	guint i;

	if (depth > MAX_VIA_DEPTH)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID, "\"via\" items nest deeper than %d", MAX_VIA_DEPTH);
		return NULL;
	}

	via = profile != NULL ? launch_profile_get_via_item(profile) : "";
	if (*via != '\0')
	{
		/* an emulator: its command, then this item's file */
		g_autoptr(LaunchProfile) via_profile = NULL;
		g_autofree gchar *file = NULL;
		g_auto(GStrv) argv = NULL;
		LaunchItem *via_item;
		gboolean placed;

		via_item = launch_library_get_item_by_id(self->library, via);
		if (via_item == NULL)
		{
			g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NOT_FOUND, "\"%s\" launches via an item that is gone",
			            launch_item_get_title(item));
			return NULL;
		}
		via_profile = launch_library_get_default_profile(self->library, via);
		command = base_command(self, via_item, via_profile, depth + 1, error);
		if (command == NULL)
			return NULL;
		file = launch_config_expand_path(launch_item_get_provider_ref(item));
		argv = launch_command_get_argv(command);
		placed = FALSE;
		for (i = 0; argv[i] != NULL; i++)
		{
			if (strstr(argv[i], "{file}") != NULL)
			{
				g_auto(GStrv) parts = g_strsplit(argv[i], "{file}", -1);

				g_free(argv[i]);
				argv[i] = g_strjoinv(file, parts);
				placed = TRUE;
			}
		}
		if (placed)
		{
			g_autoptr(LaunchCommand) rebuilt = launch_command_new((const gchar * const *)argv);
			g_auto(GStrv) changes = launch_command_list_env(command);

			for (i = 0; changes[i] != NULL; i++)
			{
				gchar *eq = strchr(changes[i], '=');

				if (eq == NULL)
					launch_command_unset_env(rebuilt, changes[i]);
				else
				{
					*eq = '\0';
					launch_command_set_env(rebuilt, changes[i], eq + 1);
				}
			}
			launch_command_set_cwd(rebuilt, launch_command_get_cwd(command));
			g_clear_pointer(&command, launch_command_unref);
			command = g_steal_pointer(&rebuilt);
		}
		else
			launch_command_append(command, file);
	}
	else if (profile != NULL && *launch_profile_get_command(profile) != '\0')
	{
		command = launch_command_new_from_string(launch_profile_get_command(profile), error);
		if (command == NULL)
			return NULL;
	}
	else
	{
		g_autoptr(LaunchItem) target = NULL;
		LaunchProvider *provider;

		/* a merged duplicate's profile launches through its own provider */
		provider = profile_provider(self, item, profile, &target);
		if (provider == NULL)
		{
			g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NOT_FOUND, "no provider \"%s\" for \"%s\"",
			            launch_item_get_provider(target), launch_item_get_title(item));
			return NULL;
		}
		command = launch_provider_build_command(provider, target, profile, error);
		if (command == NULL)
			return NULL;
	}

	/* the profile's own additions */
	if (profile != NULL)
	{
		launch_command_append_strv(command, launch_profile_get_args(profile));
		env = launch_profile_get_env(profile);
		for (i = 0; env[i] != NULL; i++)
		{
			g_auto(GStrv) pair = g_strsplit(env[i], "=", 2);

			if (pair[0] != NULL && pair[1] != NULL && *pair[0] != '\0')
				launch_command_set_env(command, pair[0], pair[1]);
		}
		if (*launch_profile_get_working_dir(profile) != '\0')
		{
			g_autofree gchar *cwd = launch_config_expand_path(launch_profile_get_working_dir(profile));

			launch_command_set_cwd(command, cwd);
		}
	}
	return g_steal_pointer(&command);
}

/* step 3: prefer the discrete GPU */
static gboolean
apply_gpu(
	LaunchCommand  *command,
	const gchar    *gpu,
	GError        **error
){
	if (gpu == NULL || *gpu == '\0')
		return TRUE;
	if (g_strcmp0(gpu, "dgpu") != 0)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID, "unknown gpu choice \"%s\" (dgpu)", gpu);
		return FALSE;
	}
	/* Mesa's PRIME offload, plus NVIDIA's when its driver is loaded */
	launch_command_set_env(command, "DRI_PRIME", "1");
	if (g_file_test("/proc/driver/nvidia", G_FILE_TEST_IS_DIR))
	{
		launch_command_set_env(command, "__NV_PRIME_RENDER_OFFLOAD", "1");
		launch_command_set_env(command, "__GLX_VENDOR_LIBRARY_NAME", "nvidia");
		launch_command_set_env(command, "__VK_LAYER_NV_optimus", "NVIDIA_only");
	}
	return TRUE;
}

/**
 * launch_service_build_command:
 * @self: a #LaunchService
 * @item: an item
 * @profile: (nullable): its profile; %NULL for the default
 * @error: return location for a #GError
 *
 * Runs the whole pipeline except the systemd scope: what would be
 * executed, for previews (`librelaunch show --command`) and tests.
 *
 * Returns: (transfer full) (nullable): the command
 */
LaunchCommand *
launch_service_build_command(
	LaunchService  *self,
	LaunchItem     *item,
	LaunchProfile  *profile,
	GError        **error
){
	g_autoptr(LaunchProfile) fallback = NULL;
	g_autoptr(LaunchCommand) command = NULL;
	const gchar * const *wrappers;
	const gchar *runner;
	const gchar *pre;
	guint i;

	g_return_val_if_fail(LAUNCH_IS_SERVICE(self), NULL);
	g_return_val_if_fail(LAUNCH_IS_ITEM(item), NULL);

	if (profile == NULL)
		profile = fallback = launch_library_get_default_profile(self->library, launch_item_get_id(item));

	/* 1-2 */
	command = base_command(self, item, profile, 0, error);
	if (command == NULL)
		return NULL;

	/* 3: the runner (Wine, Proton, umu): the profile's, or the default
	 * for Windows programs */
	runner = profile != NULL ? launch_profile_get_runner(profile) : "";
	if (*runner == '\0' && (g_strcmp0(launch_item_get_provider(item), LAUNCH_PROVIDER_WINE) == 0 ||
	                         is_windows_program(launch_command_get_program(command))))
		runner = self->config->providers.wine_default_runner != NULL ? self->config->providers.wine_default_runner : "wine";
	if (*runner != '\0' && !launch_runner_apply(self->config, runner, item, command, error))
		return NULL;
	if (profile == NULL)
		return g_steal_pointer(&command);

	/* 4 */
	if (!apply_gpu(command, launch_profile_get_gpu(profile), error))
		return NULL;

	/* 4: the first wrapper ends up outermost, so prepend from the last */
	wrappers = launch_profile_get_wrappers(profile);
	for (i = g_strv_length((gchar **)wrappers); i > 0; i--)
	{
		g_auto(GStrv) prefix = launch_wrapper_to_argv(wrappers[i - 1], error);

		if (prefix == NULL)
			return NULL;
		launch_command_prepend_strv(command, (const gchar * const *)prefix);
	}

	/* 5 */
	if (*launch_profile_get_sandbox(profile) != '\0')
	{
		g_auto(GStrv) prefix = sandbox_to_argv(launch_profile_get_sandbox(profile), error);

		if (prefix == NULL)
			return NULL;
		launch_command_prepend_strv(command, (const gchar * const *)prefix);
	}

	/* 6: sh runs the pre-launch command, then execs the program */
	pre = launch_profile_get_pre_launch(profile);
	if (*pre != '\0')
	{
		g_autofree gchar *script = g_strdup_printf("%s\nexec \"$@\"", pre);
		const gchar *prefix[5];

		prefix[0] = "/bin/sh";
		prefix[1] = "-c";
		prefix[2] = script;
		prefix[3] = "librelaunch-pre-launch";
		prefix[4] = NULL;
		launch_command_prepend_strv(command, prefix);
	}

	return g_steal_pointer(&command);
}

/* -- running ------------------------------------------------------------------------ */

/* "Half-Life 2" -> "half-life-2", for unit and log names */
static gchar *
slugify(
	const gchar *title
){
	GString *slug;
	const gchar *p;

	slug = g_string_new(NULL);
	for (p = title; *p != '\0' && slug->len < 40; p++)
	{
		if (g_ascii_isalnum(*p))
			g_string_append_c(slug, g_ascii_tolower(*p));
		else if (slug->len > 0 && slug->str[slug->len - 1] != '-')
			g_string_append_c(slug, '-');
	}
	while (slug->len > 0 && slug->str[slug->len - 1] == '-')
		g_string_truncate(slug, slug->len - 1);
	if (slug->len == 0)
		g_string_append(slug, "item");
	return g_string_free(slug, FALSE);
}

/* the log file for a new session, its directory created */
static gchar *
log_path_for(
	LaunchService *self,
	const gchar   *slug
){
	g_autofree gchar *dir = NULL;
	g_autoptr(GDateTime) now = NULL;
	g_autofree gchar *stamp = NULL;
	g_autofree gchar *name = NULL;

	if (self->config->launch.log_dir != NULL && *self->config->launch.log_dir != '\0')
		dir = launch_config_expand_path(self->config->launch.log_dir);
	else
		dir = g_build_filename(g_get_user_state_dir(), "librelaunch", "logs", NULL);
	if (g_mkdir_with_parents(dir, 0700) != 0)
		return NULL;
	now = g_date_time_new_now_local();
	stamp = g_date_time_format(now, "%Y%m%d-%H%M%S");
	name = g_strdup_printf("%s-%s-%04x.log", slug, stamp, g_random_int_range(0, 0xffff));
	return g_build_filename(dir, name, NULL);
}

/* post-exit: the profile's shell command, fire and forget */
static void
run_post_exit(
	LaunchSession *session
){
	g_autoptr(GSubprocessLauncher) launcher = NULL;
	g_autoptr(GSubprocess) process = NULL;
	g_autoptr(GError) error = NULL;
	g_autofree gchar *status = NULL;

	if (session->post_exit == NULL || *session->post_exit == '\0')
		return;
	launcher = g_subprocess_launcher_new(G_SUBPROCESS_FLAGS_NONE);
	status = g_strdup_printf("%d", session->exit_status);
	g_subprocess_launcher_setenv(launcher, "LAUNCH_ITEM_ID", launch_item_get_id(session->item), TRUE);
	g_subprocess_launcher_setenv(launcher, "LAUNCH_ITEM_TITLE", launch_item_get_title(session->item), TRUE);
	g_subprocess_launcher_setenv(launcher, "LAUNCH_EXIT_STATUS", status, TRUE);
	process = g_subprocess_launcher_spawn(launcher, &error, "/bin/sh", "-c", session->post_exit, NULL);
	if (process == NULL)
		g_warning("post-exit command of %s: %s", launch_item_get_title(session->item), error->message);
}

/* how long the program of a launcher (Steam) may take to appear after the
 * launcher itself exited, and how often its processes are looked for */
#define EXTERNAL_GRACE_SECONDS (120)
#define EXTERNAL_POLL_SECONDS  (2)

/*
 * One launch being followed.  It lives until both the launched process
 * was reaped and the session finished; with an external pattern the
 * session can finish first (the game exited, the Steam client it started
 * keeps running) or last (Steam handed over and returned at once).
 */
typedef struct
{
	LaunchService *service;          /* weak: the service may go before the game */
	LaunchSession *session;          /* strong */
	gchar         *pattern;          /* external match, or NULL */
	guint          poll_id;
	gboolean       launcher_done;
	gint           launcher_status;
	gint64         launcher_exit;    /* monotonic, µs */
	gboolean       seen;             /* the program's processes appeared */
	gboolean       finished;
} WaitData;

static void
wait_data_maybe_free(
	WaitData *data
){
	if (!data->launcher_done || !data->finished)
		return;
	if (data->service != NULL)
		g_object_remove_weak_pointer(G_OBJECT(data->service), (gpointer *)&data->service);
	g_free(data->pattern);
	g_object_unref(data->session);
	g_free(data);
}

/* the session ended: record it, clean up, tell everyone */
static void
finish_session(
	WaitData *data,
	gint      status
){
	if (data->finished)
		return;
	data->finished = TRUE;
	if (data->poll_id != 0)
	{
		g_source_remove(data->poll_id);
		data->poll_id = 0;
	}
	if (data->service != NULL)
	{
		LaunchService *self = data->service;
		guint position;

		if (data->session->id != 0)
		{
			g_autoptr(GError) end_error = NULL;

			if (!launch_library_end_session(self->library, data->session->id, status, &end_error))
				g_warning("cannot record the end of %s: %s", launch_item_get_title(data->session->item),
				          end_error->message);
		}
		launch_session_mark_exited(data->session, status);
		if (g_list_store_find(self->sessions, data->session, &position))
			g_list_store_remove(self->sessions, position);
		g_signal_emit(self, signals[SIGNAL_SESSION_ENDED], 0, data->session);
	}
	else
		launch_session_mark_exited(data->session, status);
	run_post_exit(data->session);
}

/* external tracking: are the program's processes there? */
static gboolean
on_external_poll(
	gpointer user_data
){
	WaitData *data = user_data;
	GArray *pids;

	if (data->finished)
	{
		data->poll_id = 0;
		return G_SOURCE_REMOVE;
	}
	pids = launch_process_find(data->pattern);
	g_clear_pointer(&data->session->external_pids, g_array_unref);
	data->session->external_pids = pids;
	if (pids->len > 0)
	{
		data->seen = TRUE;
		return G_SOURCE_CONTINUE;
	}
	if (data->seen)
	{
		/* the program was there and is gone: the game ended */
		data->poll_id = 0;
		finish_session(data, 0);
		wait_data_maybe_free(data);
		return G_SOURCE_REMOVE;
	}
	if (data->launcher_done &&
	    g_get_monotonic_time() - data->launcher_exit > (gint64)EXTERNAL_GRACE_SECONDS * G_USEC_PER_SEC)
	{
		/* the launcher returned and nothing ever showed up */
		data->poll_id = 0;
		finish_session(data, data->launcher_status);
		wait_data_maybe_free(data);
		return G_SOURCE_REMOVE;
	}
	return G_SOURCE_CONTINUE;
}

/* the launched process ended */
static void
on_process_exited(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	WaitData *data;
	GSubprocess *process;
	g_autoptr(GError) error = NULL;
	gint status;

	data = user_data;
	process = G_SUBPROCESS(source);
	g_subprocess_wait_finish(process, result, &error);

	/* 128 + N for death by signal N, as shells report it */
	if (g_subprocess_get_if_exited(process))
		status = g_subprocess_get_exit_status(process);
	else if (g_subprocess_get_if_signaled(process))
		status = 128 + g_subprocess_get_term_sig(process);
	else
		status = -1;

	data->launcher_done = TRUE;
	data->launcher_status = status;
	data->launcher_exit = g_get_monotonic_time();
	/* without external tracking, or when the launcher failed before the
	 * program appeared, the launcher's end is the session's end */
	if (data->poll_id == 0 || (status != 0 && !data->seen))
		finish_session(data, status);
	wait_data_maybe_free(data);
}

/**
 * launch_service_launch:
 * @self: a #LaunchService
 * @item: the item to launch
 * @profile: (nullable): a profile id or name; %NULL for the default
 * @error: return location for a #GError
 *
 * Builds the command (see #LaunchService), spawns it (in a systemd user
 * scope when available), records the session and follows it until it
 * exits.  Output goes to a log file when `launch.capture_output` is set.
 *
 * Returns: (transfer none) (nullable): the running session, owned by the
 *   service until it ends
 */
LaunchSession *
launch_service_launch(
	LaunchService  *self,
	LaunchItem     *item,
	const gchar    *profile,
	GError        **error
){
	g_autoptr(LaunchProfile) chosen = NULL;

	g_return_val_if_fail(LAUNCH_IS_SERVICE(self), NULL);
	g_return_val_if_fail(LAUNCH_IS_ITEM(item), NULL);

	chosen = launch_library_find_profile(self->library, launch_item_get_id(item), profile, error);
	if (chosen == NULL)
		return NULL;
	return launch_service_launch_profile(self, item, chosen, error);
}

/**
 * launch_service_launch_profile:
 * @self: a #LaunchService
 * @item: the item to launch
 * @chosen: the profile to launch with; it need not be saved (a copy of
 *   one with other provider data, such as the episode a media item plays)
 * @error: return location for a #GError
 *
 * Like launch_service_launch() with a #LaunchProfile instead of its name.
 *
 * Returns: (transfer none) (nullable): the running session, owned by the
 *   service until it ends
 */
LaunchSession *
launch_service_launch_profile(
	LaunchService  *self,
	LaunchItem     *item,
	LaunchProfile  *chosen,
	GError        **error
){
	g_autoptr(LaunchCommand) command = NULL;
	g_autoptr(GSubprocessLauncher) launcher = NULL;
	g_autoptr(GSubprocess) process = NULL;
	g_autoptr(LaunchSession) session = NULL;
	g_autoptr(GError) record_error = NULL;
	g_autofree gchar *slug = NULL;
	g_autofree gchar *scope = NULL;
	g_autofree gchar *log_path = NULL;
	g_auto(GStrv) argv = NULL;
	g_auto(GStrv) envp = NULL;
	GSubprocessFlags flags;
	WaitData *data;

	g_return_val_if_fail(LAUNCH_IS_SERVICE(self), NULL);
	g_return_val_if_fail(LAUNCH_IS_ITEM(item), NULL);
	g_return_val_if_fail(LAUNCH_IS_PROFILE(chosen), NULL);

	command = launch_service_build_command(self, item, chosen, error);
	if (command == NULL)
		return NULL;

	/* identify the launch to the program and its scripts (set here, not in
	 * build_command(), so previews show only what the profile asks for) */
	launch_command_set_env(command, "LAUNCH_ITEM_ID", launch_item_get_id(item));
	launch_command_set_env(command, "LAUNCH_ITEM_TITLE", launch_item_get_title(item));
	launch_command_set_env(command, "LAUNCH_PROFILE", launch_profile_get_name(chosen));

	/* launch hooks (plugins' before-launch): change the command or refuse */
	if (self->launch_hooks != NULL)
	{
		guint h;

		for (h = 0; h < self->launch_hooks->len; h++)
		{
			LaunchHook *hook = g_ptr_array_index(self->launch_hooks, h);

			if (!hook->func(self, item, command, hook->user_data, error))
				return NULL;
		}
	}

	/* 7: the scope, outermost */
	slug = slugify(launch_item_get_title(item));
	if (self->uses_scopes)
	{
		g_autofree gchar *unit = NULL;
		g_autofree gchar *description = NULL;
		const gchar *prefix[9];

		scope = g_strdup_printf("librelaunch-%s-%08x.scope", slug, g_random_int());
		unit = g_strdup_printf("--unit=%s", scope);
		description = g_strdup_printf("--description=librelaunch: %s", launch_item_get_title(item));
		prefix[0] = "systemd-run";
		prefix[1] = "--user";
		prefix[2] = "--scope";
		prefix[3] = "--collect";
		prefix[4] = "--quiet";
		prefix[5] = unit;
		prefix[6] = description;
		prefix[7] = "--";
		prefix[8] = NULL;
		launch_command_prepend_strv(command, prefix);
	}

	/* output to a log, or inherited */
	flags = G_SUBPROCESS_FLAGS_STDIN_INHERIT;
	if (self->config->launch.capture_output)
	{
		log_path = log_path_for(self, slug);
		if (log_path != NULL)
			flags |= G_SUBPROCESS_FLAGS_STDERR_MERGE;
	}
	launcher = g_subprocess_launcher_new(flags);
	if (log_path != NULL)
		g_subprocess_launcher_set_stdout_file_path(launcher, log_path);
	envp = launch_command_build_envp(command, NULL);
	g_subprocess_launcher_set_environ(launcher, envp);
	if (launch_command_get_cwd(command) != NULL)
		g_subprocess_launcher_set_cwd(launcher, launch_command_get_cwd(command));

	argv = launch_command_get_argv(command);
	process = g_subprocess_launcher_spawnv(launcher, (const gchar * const *)argv, error);
	if (process == NULL)
	{
		if (error != NULL && *error != NULL && (*error)->domain != LAUNCH_ERROR)
		{
			g_autofree gchar *message = g_strdup((*error)->message);

			g_clear_error(error);
			g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_LAUNCH, "cannot start %s: %s", launch_item_get_title(item),
			            message);
		}
		return NULL;
	}

	/* the session exists now; recording it must not lose the process */
	session = launch_session_new_running(item, launch_profile_get_id(chosen), command, process, scope, log_path);
	session->post_exit = g_strdup(launch_profile_get_post_exit(chosen));
	session->id = launch_library_begin_session(self->library, launch_item_get_id(item), launch_profile_get_id(chosen),
	                                           scope, session->pid, log_path, &record_error);
	if (session->id == 0)
		g_warning("cannot record the start of %s: %s", launch_item_get_title(item), record_error->message);

	g_list_store_append(self->sessions, session);
	data = g_new0(WaitData, 1);
	data->service = self;
	g_object_add_weak_pointer(G_OBJECT(self), (gpointer *)&data->service);
	data->session = g_object_ref(session);

	/* a launcher that hands the program to another process (Steam): follow
	 * the program's processes instead of the launcher */
	if (self->config->launch.external_tracking)
	{
		g_autoptr(LaunchItem) target = NULL;
		LaunchProvider *provider = profile_provider(self, item, chosen, &target);

		if (provider != NULL && *launch_profile_get_command(chosen) == '\0')
			data->pattern = launch_provider_get_external_match(provider, target);
		if (data->pattern != NULL && *data->pattern != '\0')
			data->poll_id = g_timeout_add_seconds(EXTERNAL_POLL_SECONDS, on_external_poll, data);
	}
	g_subprocess_wait_async(process, NULL, on_process_exited, data);
	g_signal_emit(self, signals[SIGNAL_SESSION_STARTED], 0, session);
	return session; /* the store keeps it alive */
}

/* sends @signal_name to a session: the whole scope, or the process */
static gboolean
signal_session(
	LaunchSession  *session,
	gint            signum,
	GError        **error
){
	/* a game a launcher started: its own processes, not the launcher's
	 * scope (which may hold the Steam client) */
	if (session->external_pids != NULL && session->external_pids->len > 0)
	{
		launch_process_signal_all(session->external_pids, signum);
		return TRUE;
	}
	if (session->scope != NULL)
	{
		g_autoptr(GSubprocess) kill = NULL;
		g_autofree gchar *signal_arg = g_strdup_printf("--signal=%d", signum);

		kill = g_subprocess_new(G_SUBPROCESS_FLAGS_STDOUT_SILENCE | G_SUBPROCESS_FLAGS_STDERR_SILENCE, error,
		                        "systemctl", "--user", "kill", signal_arg, session->scope, NULL);
		return kill != NULL;
	}
	if (session->subprocess != NULL)
		g_subprocess_send_signal(session->subprocess, signum);
	return TRUE;
}

/* the stop grace period ran out: kill */
static gboolean
on_kill_timeout(
	gpointer user_data
){
	LaunchSession *session;

	session = user_data;
	session->kill_timeout = 0;
	if (session->state == LAUNCH_SESSION_RUNNING)
		signal_session(session, SIGKILL, NULL);
	return G_SOURCE_REMOVE;
}

/**
 * launch_service_stop:
 * @self: a #LaunchService
 * @session: a running session
 * @force: kill at once instead of asking first
 * @error: return location for a #GError
 *
 * Asks the session to end (SIGTERM to every process of its scope, or to
 * the process without systemd) and kills it after `launch.kill_timeout`
 * seconds if it is still running; with @force kills at once.
 *
 * Returns: %TRUE if the signal was sent
 */
gboolean
launch_service_stop(
	LaunchService  *self,
	LaunchSession  *session,
	gboolean        force,
	GError        **error
){
	g_return_val_if_fail(LAUNCH_IS_SERVICE(self), FALSE);
	g_return_val_if_fail(LAUNCH_IS_SESSION(session), FALSE);

	if (session->state != LAUNCH_SESSION_RUNNING)
		return TRUE;
	if (!signal_session(session, force ? SIGKILL : SIGTERM, error))
		return FALSE;
	if (!force && session->kill_timeout == 0 && self->config->launch.kill_timeout > 0)
		session->kill_timeout = g_timeout_add_seconds_full(G_PRIORITY_DEFAULT, (guint)self->config->launch.kill_timeout,
		                                                   on_kill_timeout, g_object_ref(session), g_object_unref);
	return TRUE;
}

/* -- scanning ---------------------------------------------------------------------- */

typedef struct
{
	gchar     *provider_id;
	GPtrArray *results;   /* LaunchScanResult, or NULL on failure */
	gchar     *failure;
} ScanBatch;

static void
scan_batch_free(
	gpointer data
){
	ScanBatch *batch;

	batch = data;
	g_free(batch->provider_id);
	g_clear_pointer(&batch->results, g_ptr_array_unref);
	g_free(batch->failure);
	g_free(batch);
}

/* the worker: every importer's scan, nothing else */
static void
scan_thread(
	GTask        *task,
	gpointer      source,
	gpointer      task_data,
	GCancellable *cancellable
){
	GPtrArray *importers;
	GPtrArray *batches;
	guint i;

	(void)source;
	importers = task_data;
	batches = g_ptr_array_new_with_free_func(scan_batch_free);
	for (i = 0; i < importers->len; i++)
	{
		LaunchProvider *provider = g_ptr_array_index(importers, i);
		g_autoptr(GError) error = NULL;
		ScanBatch *batch;

		batch = g_new0(ScanBatch, 1);
		batch->provider_id = g_strdup(launch_provider_get_id(provider));
		batch->results = launch_importer_scan(LAUNCH_IMPORTER(provider), cancellable, &error);
		if (batch->results == NULL)
			batch->failure = g_strdup(error != NULL ? error->message : "unknown error");
		g_ptr_array_add(batches, batch);
	}
	g_task_return_pointer(task, batches, (GDestroyNotify)g_ptr_array_unref);
}

/* back on the main context: merge each batch into the library */
static void
on_scan_done(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	g_autoptr(GTask) outer = NULL;
	g_autoptr(GPtrArray) batches = NULL;
	g_autoptr(GError) error = NULL;
	LaunchService *self;
	guint *counts;
	GString *failures;
	guint i;

	self = LAUNCH_SERVICE(source);
	outer = user_data;
	batches = g_task_propagate_pointer(G_TASK(result), &error);
	if (batches == NULL)
	{
		g_task_return_error(outer, g_steal_pointer(&error));
		return;
	}

	counts = g_new0(guint, 2);
	failures = g_string_new(NULL);
	for (i = 0; i < batches->len; i++)
	{
		ScanBatch *batch = g_ptr_array_index(batches, i);
		g_autoptr(GError) merge_error = NULL;
		guint added;
		guint updated;

		if (batch->results == NULL)
		{
			g_string_append_printf(failures, "%s%s: %s", failures->len > 0 ? "; " : "", batch->provider_id,
			                       batch->failure);
			continue;
		}
		if (!launch_library_merge_scan(self->library, batch->provider_id, batch->results, &added, &updated,
		                               &merge_error))
		{
			g_string_append_printf(failures, "%s%s: %s", failures->len > 0 ? "; " : "", batch->provider_id,
			                       merge_error->message);
			continue;
		}
		counts[0] += added;
		counts[1] += updated;
	}

	/* a partial scan still merged what it could; failures are reported */
	if (failures->len > 0 && counts[0] == 0 && counts[1] == 0 && batches->len == 1)
	{
		g_task_return_new_error(outer, LAUNCH_ERROR, LAUNCH_ERROR_PROVIDER, "scan failed: %s", failures->str);
		g_free(counts);
	}
	else
	{
		if (failures->len > 0)
			g_warning("scan: %s", failures->str);
		g_signal_emit(self, signals[SIGNAL_SCAN_FINISHED], 0, g_task_get_task_data(outer), counts[0], counts[1]);
		g_task_return_pointer(outer, counts, g_free);
	}
	g_string_free(failures, TRUE);
}

/**
 * launch_service_scan_async:
 * @self: a #LaunchService
 * @provider_id: (nullable): one provider to scan; %NULL scans every
 *   enabled importer
 * @cancellable: (nullable): a #GCancellable
 * @callback: (scope async): called when the scan is merged
 * @user_data: data for @callback
 *
 * Scans off the main context and merges the results into the library
 * (see launch_library_merge_scan()).  Naming a provider scans it even
 * when it is disabled in the configuration.
 */
void
launch_service_scan_async(
	LaunchService       *self,
	const gchar         *provider_id,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
){
	g_autoptr(GTask) worker = NULL;
	GTask *outer;
	GPtrArray *importers;
	GListModel *providers;
	guint i;
	guint n;

	g_return_if_fail(LAUNCH_IS_SERVICE(self));

	outer = g_task_new(self, cancellable, callback, user_data);
	g_task_set_source_tag(outer, launch_service_scan_async);
	/* the provider named, for LaunchService::scan-finished */
	g_task_set_task_data(outer, g_strdup(provider_id), g_free);

	/* choose the importers on this thread; scan them on another */
	importers = g_ptr_array_new_with_free_func(g_object_unref);
	providers = launch_provider_registry_list(self->providers);
	n = g_list_model_get_n_items(providers);
	for (i = 0; i < n; i++)
	{
		g_autoptr(LaunchProvider) provider = g_list_model_get_item(providers, i);
		const gchar *id = launch_provider_get_id(provider);

		if (!LAUNCH_IS_IMPORTER(provider))
			continue;
		if (provider_id != NULL ? g_strcmp0(id, provider_id) != 0 : !launch_service_is_provider_enabled(self, id))
			continue;
		g_ptr_array_add(importers, g_object_ref(provider));
	}
	if (provider_id != NULL && importers->len == 0)
	{
		g_ptr_array_unref(importers);
		g_task_return_new_error(outer, LAUNCH_ERROR, LAUNCH_ERROR_NOT_FOUND, "no provider \"%s\" that can scan",
		                        provider_id);
		g_object_unref(outer);
		return;
	}

	worker = g_task_new(self, cancellable, on_scan_done, outer);
	g_task_set_task_data(worker, importers, (GDestroyNotify)g_ptr_array_unref);
	g_task_run_in_thread(worker, scan_thread);
}

/**
 * launch_service_scan_finish:
 * @self: a #LaunchService
 * @result: the #GAsyncResult
 * @added: (out) (optional): new items
 * @updated: (out) (optional): changed items
 * @error: return location for a #GError
 *
 * Returns: %TRUE if the scan ran (a provider that failed while others
 *   worked is logged, not an error)
 */
gboolean
launch_service_scan_finish(
	LaunchService  *self,
	GAsyncResult   *result,
	guint          *added,
	guint          *updated,
	GError        **error
){
	guint *counts;

	g_return_val_if_fail(LAUNCH_IS_SERVICE(self), FALSE);
	g_return_val_if_fail(g_task_is_valid(result, self), FALSE);

	counts = g_task_propagate_pointer(G_TASK(result), error);
	if (counts == NULL)
		return FALSE;
	if (added != NULL)
		*added = counts[0];
	if (updated != NULL)
		*updated = counts[1];
	g_free(counts);
	return TRUE;
}
