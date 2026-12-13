/* launch-library-records.c - profiles, notes, links, metadata, artwork,
 *                            collections
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The per-item records of #LaunchLibrary.  Same rules as the items: every
 * write is one transaction, validated, followed by a signal.
 */

#include <string.h>
#include "store/launch-library-private.h"

#define PROFILE_COLUMNS \
	"id, item_id, name, position, is_default, command, args, working_dir, env, wrappers, runner, sandbox," \
	" gpu, pre_launch, post_exit, via_item, provider_data, version"

/* -- profiles ---------------------------------------------------------------- */

static LaunchProfile *
profile_from_row(
	OrmRow *row
){
	LaunchProfile *profile;
	g_auto(GStrv) args = NULL;
	g_auto(GStrv) env = NULL;
	g_auto(GStrv) wrappers = NULL;

	profile = launch_profile_new(orm_row_get_string(row, 2));
	launch_profile_load_identity(profile, orm_row_get_string(row, 0), orm_row_get_string(row, 1),
	                             orm_row_get_integer(row, 17), orm_row_get_integer(row, 4) != 0,
	                             (gint)orm_row_get_integer(row, 3));
	args = launch_library_json_to_strv(orm_row_get_string(row, 6));
	env = launch_library_json_to_strv(orm_row_get_string(row, 8));
	wrappers = launch_library_json_to_strv(orm_row_get_string(row, 9));
	launch_profile_set_command(profile, orm_row_get_string(row, 5));
	launch_profile_set_args(profile, (const gchar * const *)args);
	launch_profile_set_working_dir(profile, orm_row_get_string(row, 7));
	launch_profile_set_env(profile, (const gchar * const *)env);
	launch_profile_set_wrappers(profile, (const gchar * const *)wrappers);
	launch_profile_set_runner(profile, orm_row_get_string(row, 10));
	launch_profile_set_sandbox(profile, orm_row_get_string(row, 11));
	launch_profile_set_gpu(profile, orm_row_get_string(row, 12));
	launch_profile_set_pre_launch(profile, orm_row_get_string(row, 13));
	launch_profile_set_post_exit(profile, orm_row_get_string(row, 14));
	launch_profile_set_via_item(profile, orm_row_get_string(row, 15));
	launch_profile_set_provider_data(profile, orm_row_get_string(row, 16));
	return profile;
}

/**
 * launch_library_list_profiles:
 * @self: a #LaunchLibrary
 * @item_id: an item id
 *
 * Returns: (transfer full): a #GListModel of fresh #LaunchProfile
 *   objects, default first, then by position
 */
GListModel *
launch_library_list_profiles(
	LaunchLibrary *self,
	const gchar   *item_id
){
	g_autoptr(OrmResult) result = NULL;
	GListStore *store;

	g_return_val_if_fail(LAUNCH_IS_LIBRARY(self), NULL);

	store = g_list_store_new(LAUNCH_TYPE_PROFILE);
	result = launch_store_query(self->store, NULL,
	                            "SELECT " PROFILE_COLUMNS " FROM profiles WHERE item_id = ?"
	                            " ORDER BY is_default DESC, position, name",
	                            LS_STR(item_id), NULL);
	while (result != NULL && orm_result_next(result))
	{
		g_autoptr(LaunchProfile) profile = profile_from_row(orm_result_get_row(result));

		g_list_store_append(store, profile);
	}
	return G_LIST_MODEL(store);
}

/**
 * launch_library_get_profile:
 * @self: a #LaunchLibrary
 * @profile_id: a profile id
 *
 * Returns: (transfer full) (nullable): a fresh copy of the profile
 */
LaunchProfile *
launch_library_get_profile(
	LaunchLibrary *self,
	const gchar   *profile_id
){
	g_autoptr(OrmResult) result = NULL;

	g_return_val_if_fail(LAUNCH_IS_LIBRARY(self), NULL);

	result = launch_store_query(self->store, NULL, "SELECT " PROFILE_COLUMNS " FROM profiles WHERE id = ?",
	                            LS_STR(profile_id), NULL);
	if (result == NULL || !orm_result_next(result))
		return NULL;
	return profile_from_row(orm_result_get_row(result));
}

/**
 * launch_library_get_default_profile:
 * @self: a #LaunchLibrary
 * @item_id: an item id
 *
 * Returns: (transfer full) (nullable): the item's default profile
 */
LaunchProfile *
launch_library_get_default_profile(
	LaunchLibrary *self,
	const gchar   *item_id
){
	g_autoptr(GListModel) profiles = NULL;

	g_return_val_if_fail(LAUNCH_IS_LIBRARY(self), NULL);

	profiles = launch_library_list_profiles(self, item_id);
	return g_list_model_get_item(profiles, 0); /* default sorts first */
}

/**
 * launch_library_find_profile:
 * @self: a #LaunchLibrary
 * @item_id: an item id
 * @id_or_name: (nullable): a profile id or name (case-insensitive);
 *   %NULL or empty for the default
 * @error: return location for a #GError
 *
 * Returns: (transfer full) (nullable): the profile
 */
LaunchProfile *
launch_library_find_profile(
	LaunchLibrary  *self,
	const gchar    *item_id,
	const gchar    *id_or_name,
	GError        **error
){
	g_autoptr(GListModel) profiles = NULL;
	guint i;

	g_return_val_if_fail(LAUNCH_IS_LIBRARY(self), NULL);

	if (!launch_library_require_item(self, item_id, error))
		return NULL;
	profiles = launch_library_list_profiles(self, item_id);
	if (id_or_name == NULL || *id_or_name == '\0')
	{
		if (g_list_model_get_n_items(profiles) > 0)
			return g_list_model_get_item(profiles, 0);
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NOT_FOUND, "the item has no profile");
		return NULL;
	}
	for (i = 0; i < g_list_model_get_n_items(profiles); i++)
	{
		g_autoptr(LaunchProfile) profile = g_list_model_get_item(profiles, i);

		if (g_strcmp0(launch_profile_get_id(profile), id_or_name) == 0 ||
		    g_ascii_strcasecmp(launch_profile_get_name(profile), id_or_name) == 0)
			return g_steal_pointer(&profile);
	}
	g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NOT_FOUND, "no profile \"%s\"", id_or_name);
	return NULL;
}

/* rejects profiles that could never launch */
static gboolean
validate_profile(
	LaunchLibrary  *self,
	const gchar    *item_id,
	LaunchProfile  *profile,
	GError        **error
){
	const gchar * const *env;
	const gchar *command;
	const gchar *via;
	guint i;

	if (*launch_profile_get_name(profile) == '\0')
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID, "a profile needs a name");
		return FALSE;
	}
	command = launch_profile_get_command(profile);
	if (*command != '\0')
	{
		g_auto(GStrv) argv = NULL;
		g_autoptr(GError) parse_error = NULL;

		if (!g_shell_parse_argv(command, NULL, &argv, &parse_error))
		{
			g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID, "profile \"%s\": the command does not parse: %s",
			            launch_profile_get_name(profile), parse_error->message);
			return FALSE;
		}
	}
	env = launch_profile_get_env(profile);
	for (i = 0; env[i] != NULL; i++)
	{
		const gchar *eq = strchr(env[i], '=');

		if (eq == NULL || eq == env[i])
		{
			g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID,
			            "profile \"%s\": environment entry \"%s\" is not KEY=VALUE", launch_profile_get_name(profile),
			            env[i]);
			return FALSE;
		}
	}
	via = launch_profile_get_via_item(profile);
	if (*via != '\0' && (g_strcmp0(via, item_id) == 0 || launch_library_get_item_by_id(self, via) == NULL))
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID,
		            "profile \"%s\": \"via\" must name another item in the library", launch_profile_get_name(profile));
		return FALSE;
	}
	return TRUE;
}

/**
 * launch_library_save_profile:
 * @self: a #LaunchLibrary
 * @item_id: the owning item's id
 * @profile: a new profile, or one read from this library
 * @error: return location for a #GError
 *
 * Inserts a new profile (it gets an id) or updates an existing one, with
 * the same optimistic version check as items.  The command must parse as
 * a command line, environment entries must be `KEY=VALUE`, and a "via"
 * item must exist and differ from the item itself.
 *
 * Returns: %TRUE on success
 */
gboolean
launch_library_save_profile(
	LaunchLibrary  *self,
	const gchar    *item_id,
	LaunchProfile  *profile,
	GError        **error
){
	g_autofree gchar *args = NULL;
	g_autofree gchar *env = NULL;
	g_autofree gchar *wrappers = NULL;
	g_autoptr(OrmResult) count = NULL;
	gint64 n;

	g_return_val_if_fail(LAUNCH_IS_LIBRARY(self), FALSE);
	g_return_val_if_fail(LAUNCH_IS_PROFILE(profile), FALSE);

	if (!launch_library_require_item(self, item_id, error) || !validate_profile(self, item_id, profile, error))
		return FALSE;
	if (launch_profile_get_item_id(profile) != NULL && g_strcmp0(launch_profile_get_item_id(profile), item_id) != 0)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID, "profile \"%s\" belongs to another item",
		            launch_profile_get_name(profile));
		return FALSE;
	}

	if (!launch_store_begin(self->store, error))
		return FALSE;

	if (launch_profile_get_id(profile) == NULL)
	{
		/* new: the first profile of an item becomes its default */
		count = launch_store_query(self->store, error, "SELECT count(*) FROM profiles WHERE item_id = ?",
		                           LS_STR(item_id), NULL);
		n = count != NULL && orm_result_next(count) ? orm_row_get_integer(orm_result_get_row(count), 0) : 0;
		g_clear_object(&count);
		if (!launch_library_insert_profile_row(self, item_id, profile, n == 0,
		                                       MAX(launch_profile_get_position(profile), (gint)n), error))
			goto fail;
	}
	else
	{
		args = launch_library_strv_to_json(launch_profile_get_args(profile));
		env = launch_library_strv_to_json(launch_profile_get_env(profile));
		wrappers = launch_library_strv_to_json(launch_profile_get_wrappers(profile));
		if (!launch_store_exec(self->store, error,
		                       "UPDATE profiles SET name = ?, position = ?, command = ?, args = ?, working_dir = ?,"
		                       " env = ?, wrappers = ?, runner = ?, sandbox = ?, gpu = ?, pre_launch = ?,"
		                       " post_exit = ?, via_item = ?, provider_data = ?, version = version + 1"
		                       " WHERE id = ? AND version = ?",
		                       LS_STR(launch_profile_get_name(profile)), LS_INT(launch_profile_get_position(profile)),
		                       LS_STR(launch_profile_get_command(profile)), LS_STR(args),
		                       LS_STR(launch_profile_get_working_dir(profile)), LS_STR(env), LS_STR(wrappers),
		                       LS_STR(launch_profile_get_runner(profile)), LS_STR(launch_profile_get_sandbox(profile)),
		                       LS_STR(launch_profile_get_gpu(profile)), LS_STR(launch_profile_get_pre_launch(profile)),
		                       LS_STR(launch_profile_get_post_exit(profile)),
		                       LS_STR(launch_profile_get_via_item(profile)),
		                       LS_STR(launch_profile_get_provider_data(profile)), LS_STR(launch_profile_get_id(profile)),
		                       LS_INT(launch_profile_get_version(profile)), NULL))
			goto fail;
		if (launch_store_changes(self->store) == 0)
		{
			launch_store_rollback(self->store);
			g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_CONFLICT,
			            "profile \"%s\" was changed or removed elsewhere since it was read",
			            launch_profile_get_name(profile));
			return FALSE;
		}
		launch_profile_load_identity(profile, launch_profile_get_id(profile), item_id,
		                             launch_profile_get_version(profile) + 1, launch_profile_get_is_default(profile),
		                             launch_profile_get_position(profile));
	}
	if (!launch_store_commit(self->store, error))
		goto fail;
	launch_library_emit_records(self, item_id, "profiles");
	return TRUE;

fail:
	launch_store_rollback(self->store);
	return FALSE;
}

/* the item a profile belongs to, or NULL */
static gchar *
profile_item_id(
	LaunchLibrary *self,
	const gchar   *profile_id
){
	g_autoptr(OrmResult) result = NULL;

	result = launch_store_query(self->store, NULL, "SELECT item_id FROM profiles WHERE id = ?", LS_STR(profile_id),
	                            NULL);
	if (result == NULL || !orm_result_next(result))
		return NULL;
	return g_strdup(orm_row_get_string(orm_result_get_row(result), 0));
}

/**
 * launch_library_remove_profile:
 * @self: a #LaunchLibrary
 * @profile_id: a profile id
 * @error: return location for a #GError
 *
 * Removes a profile.  An item keeps at least one profile: removing the
 * last is %LAUNCH_ERROR_INVALID.  Removing the default makes the next
 * profile the default.
 *
 * Returns: %TRUE on success
 */
gboolean
launch_library_remove_profile(
	LaunchLibrary  *self,
	const gchar    *profile_id,
	GError        **error
){
	g_autofree gchar *item_id = NULL;
	g_autoptr(OrmResult) count = NULL;

	g_return_val_if_fail(LAUNCH_IS_LIBRARY(self), FALSE);

	item_id = profile_item_id(self, profile_id);
	if (item_id == NULL)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NOT_FOUND, "no profile with id \"%s\"",
		            profile_id != NULL ? profile_id : "");
		return FALSE;
	}
	count = launch_store_query(self->store, error, "SELECT count(*) FROM profiles WHERE item_id = ?",
	                           LS_STR(item_id), NULL);
	if (count == NULL)
		return FALSE;
	if (orm_result_next(count) && orm_row_get_integer(orm_result_get_row(count), 0) <= 1)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID, "an item keeps at least one profile");
		return FALSE;
	}

	if (!launch_store_begin(self->store, error))
		return FALSE;
	if (!launch_store_exec(self->store, error, "DELETE FROM profiles WHERE id = ?", LS_STR(profile_id), NULL) ||
	    !launch_store_exec(self->store, error,
	                       "UPDATE profiles SET is_default = 1, version = version + 1 WHERE id ="
	                       " (SELECT id FROM profiles WHERE item_id = ? ORDER BY position, name LIMIT 1)"
	                       " AND NOT EXISTS (SELECT 1 FROM profiles WHERE item_id = ? AND is_default = 1)",
	                       LS_STR(item_id), LS_STR(item_id), NULL) ||
	    !launch_store_commit(self->store, error))
	{
		launch_store_rollback(self->store);
		return FALSE;
	}
	launch_library_emit_records(self, item_id, "profiles");
	return TRUE;
}

/**
 * launch_library_set_default_profile:
 * @self: a #LaunchLibrary
 * @profile_id: a profile id
 * @error: return location for a #GError
 *
 * Makes @profile_id its item's default profile.
 *
 * Returns: %TRUE on success
 */
gboolean
launch_library_set_default_profile(
	LaunchLibrary  *self,
	const gchar    *profile_id,
	GError        **error
){
	g_autofree gchar *item_id = NULL;

	g_return_val_if_fail(LAUNCH_IS_LIBRARY(self), FALSE);

	item_id = profile_item_id(self, profile_id);
	if (item_id == NULL)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NOT_FOUND, "no profile with id \"%s\"",
		            profile_id != NULL ? profile_id : "");
		return FALSE;
	}
	if (!launch_store_begin(self->store, error))
		return FALSE;
	if (!launch_store_exec(self->store, error,
	                       "UPDATE profiles SET is_default = (id = ?), version = version + 1 WHERE item_id = ?"
	                       " AND is_default != (id = ?)",
	                       LS_STR(profile_id), LS_STR(item_id), LS_STR(profile_id), NULL) ||
	    !launch_store_commit(self->store, error))
	{
		launch_store_rollback(self->store);
		return FALSE;
	}
	launch_library_emit_records(self, item_id, "profiles");
	return TRUE;
}

/* -- notes --------------------------------------------------------------------- */

static LaunchNote *
note_from_row(
	OrmRow *row
){
	LaunchNote *note;

	note = g_new0(LaunchNote, 1);
	note->id = orm_row_get_integer(row, 0);
	note->item_id = g_strdup(orm_row_get_string(row, 1));
	note->text = g_strdup(orm_row_get_string(row, 2));
	note->created = orm_row_get_integer(row, 3);
	note->updated = orm_row_get_integer(row, 4);
	return note;
}

/**
 * launch_library_add_note:
 * @self: a #LaunchLibrary
 * @item_id: an item id
 * @text: the note (org-mode text; must not be empty)
 * @error: return location for a #GError
 *
 * Returns: (transfer full) (nullable): the stored note
 */
LaunchNote *
launch_library_add_note(
	LaunchLibrary  *self,
	const gchar    *item_id,
	const gchar    *text,
	GError        **error
){
	LaunchNote *note;
	gint64 now;

	g_return_val_if_fail(LAUNCH_IS_LIBRARY(self), NULL);

	if (!launch_library_require_item(self, item_id, error))
		return NULL;
	if (text == NULL || *text == '\0' || !g_utf8_validate(text, -1, NULL))
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID, "a note needs text");
		return NULL;
	}
	now = launch_library_now();
	if (!launch_store_begin(self->store, error))
		return NULL;
	if (!launch_store_exec(self->store, error,
	                       "INSERT INTO notes (item_id, text, created_at, updated_at) VALUES (?, ?, ?, ?)",
	                       LS_STR(item_id), LS_STR(text), LS_INT(now), LS_INT(now), NULL))
		goto fail;
	note = g_new0(LaunchNote, 1);
	note->id = launch_store_last_insert_rowid(self->store);
	if (!launch_library_refresh_fts(self, item_id, error) || !launch_store_commit(self->store, error))
	{
		g_free(note);
		goto fail;
	}
	note->item_id = g_strdup(item_id);
	note->text = g_strdup(text);
	note->created = now;
	note->updated = now;
	launch_library_emit_records(self, item_id, "notes");
	return note;

fail:
	launch_store_rollback(self->store);
	return NULL;
}

/* the item of a note or link row, or NULL */
static gchar *
record_item_id(
	LaunchLibrary *self,
	const gchar   *table,
	gint64         id
){
	g_autoptr(OrmResult) result = NULL;
	g_autofree gchar *sql = NULL;

	/* @table is one of two literals from this file, never input */
	sql = g_strdup_printf("SELECT item_id FROM %s WHERE id = ?", table);
	result = launch_store_query(self->store, NULL, sql, LS_INT(id), NULL);
	if (result == NULL || !orm_result_next(result))
		return NULL;
	return g_strdup(orm_row_get_string(orm_result_get_row(result), 0));
}

/**
 * launch_library_update_note:
 * @self: a #LaunchLibrary
 * @note_id: a note id
 * @text: the new text (not empty)
 * @error: return location for a #GError
 *
 * Returns: %TRUE on success
 */
gboolean
launch_library_update_note(
	LaunchLibrary  *self,
	gint64          note_id,
	const gchar    *text,
	GError        **error
){
	g_autofree gchar *item_id = NULL;

	g_return_val_if_fail(LAUNCH_IS_LIBRARY(self), FALSE);

	item_id = record_item_id(self, "notes", note_id);
	if (item_id == NULL)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NOT_FOUND, "no note %" G_GINT64_FORMAT, note_id);
		return FALSE;
	}
	if (text == NULL || *text == '\0' || !g_utf8_validate(text, -1, NULL))
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID, "a note needs text");
		return FALSE;
	}
	if (!launch_store_begin(self->store, error))
		return FALSE;
	if (!launch_store_exec(self->store, error, "UPDATE notes SET text = ?, updated_at = ? WHERE id = ?",
	                       LS_STR(text), LS_INT(launch_library_now()), LS_INT(note_id), NULL) ||
	    !launch_library_refresh_fts(self, item_id, error) || !launch_store_commit(self->store, error))
	{
		launch_store_rollback(self->store);
		return FALSE;
	}
	launch_library_emit_records(self, item_id, "notes");
	return TRUE;
}

/**
 * launch_library_remove_note:
 * @self: a #LaunchLibrary
 * @note_id: a note id
 * @error: return location for a #GError
 *
 * Returns: %TRUE on success
 */
gboolean
launch_library_remove_note(
	LaunchLibrary  *self,
	gint64          note_id,
	GError        **error
){
	g_autofree gchar *item_id = NULL;

	g_return_val_if_fail(LAUNCH_IS_LIBRARY(self), FALSE);

	item_id = record_item_id(self, "notes", note_id);
	if (item_id == NULL)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NOT_FOUND, "no note %" G_GINT64_FORMAT, note_id);
		return FALSE;
	}
	if (!launch_store_begin(self->store, error))
		return FALSE;
	if (!launch_store_exec(self->store, error, "DELETE FROM notes WHERE id = ?", LS_INT(note_id), NULL) ||
	    !launch_library_refresh_fts(self, item_id, error) || !launch_store_commit(self->store, error))
	{
		launch_store_rollback(self->store);
		return FALSE;
	}
	launch_library_emit_records(self, item_id, "notes");
	return TRUE;
}

/**
 * launch_library_list_notes:
 * @self: a #LaunchLibrary
 * @item_id: an item id
 *
 * Returns: (transfer container) (element-type LaunchNote): free with g_ptr_array_unref(), which frees the elements; the notes, oldest
 *   first
 */
GPtrArray *
launch_library_list_notes(
	LaunchLibrary *self,
	const gchar   *item_id
){
	g_autoptr(OrmResult) result = NULL;
	GPtrArray *out;

	g_return_val_if_fail(LAUNCH_IS_LIBRARY(self), NULL);

	out = g_ptr_array_new_with_free_func((GDestroyNotify)launch_note_free);
	result = launch_store_query(self->store, NULL,
	                            "SELECT id, item_id, text, created_at, updated_at FROM notes WHERE item_id = ?"
	                            " ORDER BY created_at, id",
	                            LS_STR(item_id), NULL);
	while (result != NULL && orm_result_next(result))
		g_ptr_array_add(out, note_from_row(orm_result_get_row(result)));
	return out;
}

/* -- links ----------------------------------------------------------------------- */

/* only addresses a desktop can open safely */
static gboolean
validate_url(
	const gchar  *url,
	GError      **error
){
	g_autofree gchar *scheme = NULL;

	scheme = url != NULL ? g_uri_parse_scheme(url) : NULL;
	if (scheme == NULL || (g_ascii_strcasecmp(scheme, "http") != 0 && g_ascii_strcasecmp(scheme, "https") != 0 &&
	                       g_ascii_strcasecmp(scheme, "file") != 0 && g_ascii_strcasecmp(scheme, "steam") != 0 &&
	                       g_ascii_strcasecmp(scheme, "lutris") != 0 && g_ascii_strcasecmp(scheme, "mailto") != 0))
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID,
		            "\"%s\" is not an http(s), file, steam, lutris or mailto address", url != NULL ? url : "");
		return FALSE;
	}
	return g_uri_is_valid(url, G_URI_FLAGS_NONE, error);
}

/**
 * launch_library_add_link:
 * @self: a #LaunchLibrary
 * @item_id: an item id
 * @url: an http(s), file, steam, lutris or mailto address
 * @label: (nullable): a label
 * @kind: (nullable): "store", "wiki", "guide", "video", ... ("other")
 * @error: return location for a #GError
 *
 * Returns: (transfer full) (nullable): the stored link
 */
LaunchLink *
launch_library_add_link(
	LaunchLibrary  *self,
	const gchar    *item_id,
	const gchar    *url,
	const gchar    *label,
	const gchar    *kind,
	GError        **error
){
	g_autoptr(OrmResult) next = NULL;
	LaunchLink *link;
	gint position;

	g_return_val_if_fail(LAUNCH_IS_LIBRARY(self), NULL);

	if (!launch_library_require_item(self, item_id, error))
		return NULL;
	if (!validate_url(url, error))
	{
		/* restate GLib's URI errors in our domain */
		if (error != NULL && *error != NULL && (*error)->domain != LAUNCH_ERROR)
		{
			g_autofree gchar *message = g_strdup((*error)->message);

			g_clear_error(error);
			g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID, "%s", message);
		}
		return NULL;
	}
	if (kind == NULL || *kind == '\0')
		kind = "other";
	next = launch_store_query(self->store, error,
	                          "SELECT coalesce(max(position) + 1, 0) FROM links WHERE item_id = ?", LS_STR(item_id),
	                          NULL);
	position = next != NULL && orm_result_next(next) ? (gint)orm_row_get_integer(orm_result_get_row(next), 0) : 0;
	if (!launch_store_exec(self->store, error,
	                       "INSERT INTO links (item_id, url, label, kind, position) VALUES (?, ?, ?, ?, ?)",
	                       LS_STR(item_id), LS_STR(url), LS_STR(label), LS_STR(kind), LS_INT(position), NULL))
		return NULL;
	link = g_new0(LaunchLink, 1);
	link->id = launch_store_last_insert_rowid(self->store);
	link->item_id = g_strdup(item_id);
	link->url = g_strdup(url);
	link->label = g_strdup(label != NULL ? label : "");
	link->kind = g_strdup(kind);
	link->position = position;
	launch_library_emit_records(self, item_id, "links");
	return link;
}

/**
 * launch_library_remove_link:
 * @self: a #LaunchLibrary
 * @link_id: a link id
 * @error: return location for a #GError
 *
 * Returns: %TRUE on success
 */
gboolean
launch_library_remove_link(
	LaunchLibrary  *self,
	gint64          link_id,
	GError        **error
){
	g_autofree gchar *item_id = NULL;

	g_return_val_if_fail(LAUNCH_IS_LIBRARY(self), FALSE);

	item_id = record_item_id(self, "links", link_id);
	if (item_id == NULL)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NOT_FOUND, "no link %" G_GINT64_FORMAT, link_id);
		return FALSE;
	}
	if (!launch_store_exec(self->store, error, "DELETE FROM links WHERE id = ?", LS_INT(link_id), NULL))
		return FALSE;
	launch_library_emit_records(self, item_id, "links");
	return TRUE;
}

/**
 * launch_library_list_links:
 * @self: a #LaunchLibrary
 * @item_id: an item id
 *
 * Returns: (transfer container) (element-type LaunchLink): free with g_ptr_array_unref(), which frees the elements; the links in order
 */
GPtrArray *
launch_library_list_links(
	LaunchLibrary *self,
	const gchar   *item_id
){
	g_autoptr(OrmResult) result = NULL;
	GPtrArray *out;

	g_return_val_if_fail(LAUNCH_IS_LIBRARY(self), NULL);

	out = g_ptr_array_new_with_free_func((GDestroyNotify)launch_link_free);
	result = launch_store_query(self->store, NULL,
	                            "SELECT id, item_id, url, label, kind, position FROM links WHERE item_id = ?"
	                            " ORDER BY position, id",
	                            LS_STR(item_id), NULL);
	while (result != NULL && orm_result_next(result))
	{
		OrmRow *row = orm_result_get_row(result);
		LaunchLink *link = g_new0(LaunchLink, 1);

		link->id = orm_row_get_integer(row, 0);
		link->item_id = g_strdup(orm_row_get_string(row, 1));
		link->url = g_strdup(orm_row_get_string(row, 2));
		link->label = g_strdup(orm_row_get_string(row, 3));
		link->kind = g_strdup(orm_row_get_string(row, 4));
		link->position = (gint)orm_row_get_integer(row, 5);
		g_ptr_array_add(out, link);
	}
	return out;
}

/* -- metadata ---------------------------------------------------------------------- */

/* metadata keys are identifiers: lowercase letters, digits, '_' and '.' */
static gboolean
validate_key(
	const gchar  *key,
	GError      **error
){
	const gchar *p;

	if (key == NULL || *key == '\0' || strlen(key) > 64)
		goto bad;
	for (p = key; *p != '\0'; p++)
	{
		if (!g_ascii_islower(*p) && !g_ascii_isdigit(*p) && *p != '_' && *p != '.')
			goto bad;
	}
	return TRUE;

bad:
	g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID,
	            "metadata key \"%s\" must be 1-64 lowercase letters, digits, '_' or '.'", key != NULL ? key : "");
	return FALSE;
}

/**
 * launch_library_set_metadata:
 * @self: a #LaunchLibrary
 * @item_id: an item id
 * @key: a field name ("developer", "genres", "release_date")
 * @value: (nullable): the value; %NULL or empty removes the field
 * @source: (nullable): who sets it ("user" when %NULL)
 * @error: return location for a #GError
 *
 * A value set by "user" is never overwritten by a metadata source; a
 * source's value replaces another source's.
 *
 * Returns: %TRUE on success (also when a user value was kept)
 */
gboolean
launch_library_set_metadata(
	LaunchLibrary  *self,
	const gchar    *item_id,
	const gchar    *key,
	const gchar    *value,
	const gchar    *source,
	GError        **error
){
	g_return_val_if_fail(LAUNCH_IS_LIBRARY(self), FALSE);

	if (!launch_library_require_item(self, item_id, error) || !validate_key(key, error))
		return FALSE;
	if (source == NULL || *source == '\0')
		source = "user";

	if (value == NULL || *value == '\0')
	{
		if (!launch_store_exec(self->store, error, "DELETE FROM metadata WHERE item_id = ? AND key = ?",
		                       LS_STR(item_id), LS_STR(key), NULL))
			return FALSE;
	}
	else if (!launch_store_exec(self->store, error,
	                            "INSERT INTO metadata (item_id, key, value, source, updated_at) VALUES (?, ?, ?, ?, ?)"
	                            " ON CONFLICT(item_id, key) DO UPDATE SET value = excluded.value,"
	                            " source = excluded.source, updated_at = excluded.updated_at"
	                            " WHERE metadata.source != 'user' OR excluded.source = 'user'",
	                            LS_STR(item_id), LS_STR(key), LS_STR(value), LS_STR(source),
	                            LS_INT(launch_library_now()), NULL))
		return FALSE;
	launch_library_emit_records(self, item_id, "metadata");
	return TRUE;
}

/**
 * launch_library_get_metadata:
 * @self: a #LaunchLibrary
 * @item_id: an item id
 * @key: a field name
 *
 * Returns: (transfer full) (nullable): the value
 */
gchar *
launch_library_get_metadata(
	LaunchLibrary *self,
	const gchar   *item_id,
	const gchar   *key
){
	g_autoptr(OrmResult) result = NULL;

	g_return_val_if_fail(LAUNCH_IS_LIBRARY(self), NULL);

	result = launch_store_query(self->store, NULL, "SELECT value FROM metadata WHERE item_id = ? AND key = ?",
	                            LS_STR(item_id), LS_STR(key), NULL);
	if (result == NULL || !orm_result_next(result))
		return NULL;
	return g_strdup(orm_row_get_string(orm_result_get_row(result), 0));
}

/**
 * launch_library_list_metadata:
 * @self: a #LaunchLibrary
 * @item_id: an item id
 *
 * Returns: (transfer container) (element-type LaunchMetadataEntry): free with g_ptr_array_unref(), which frees the elements; the fields,
 *   by key
 */
GPtrArray *
launch_library_list_metadata(
	LaunchLibrary *self,
	const gchar   *item_id
){
	g_autoptr(OrmResult) result = NULL;
	GPtrArray *out;

	g_return_val_if_fail(LAUNCH_IS_LIBRARY(self), NULL);

	out = g_ptr_array_new_with_free_func((GDestroyNotify)launch_metadata_entry_free);
	result = launch_store_query(self->store, NULL,
	                            "SELECT key, value, source, updated_at FROM metadata WHERE item_id = ? ORDER BY key",
	                            LS_STR(item_id), NULL);
	while (result != NULL && orm_result_next(result))
	{
		OrmRow *row = orm_result_get_row(result);
		LaunchMetadataEntry *entry = g_new0(LaunchMetadataEntry, 1);

		entry->key = g_strdup(orm_row_get_string(row, 0));
		entry->value = g_strdup(orm_row_get_string(row, 1));
		entry->source = g_strdup(orm_row_get_string(row, 2));
		entry->updated = orm_row_get_integer(row, 3);
		g_ptr_array_add(out, entry);
	}
	return out;
}

/* -- artwork ------------------------------------------------------------------------- */

/**
 * launch_library_set_artwork:
 * @self: a #LaunchLibrary
 * @item_id: an item id
 * @kind: which artwork
 * @path: (nullable): a local image file
 * @url: (nullable): where it came from
 * @source: (nullable): who sets it ("user" when %NULL)
 * @error: return location for a #GError
 *
 * Records one piece of artwork; with both @path and @url empty the
 * record is removed.  Like metadata, a "user" choice is never replaced
 * by a source's.
 *
 * Returns: %TRUE on success
 */
gboolean
launch_library_set_artwork(
	LaunchLibrary      *self,
	const gchar        *item_id,
	LaunchArtworkKind   kind,
	const gchar        *path,
	const gchar        *url,
	const gchar        *source,
	GError            **error
){
	const gchar *kind_nick;

	g_return_val_if_fail(LAUNCH_IS_LIBRARY(self), FALSE);

	if (!launch_library_require_item(self, item_id, error))
		return FALSE;
	kind_nick = launch_enum_to_nick(LAUNCH_TYPE_ARTWORK_KIND, kind);
	if (kind_nick == NULL)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID, "unknown artwork kind %d", (gint)kind);
		return FALSE;
	}
	if (source == NULL || *source == '\0')
		source = "user";

	if ((path == NULL || *path == '\0') && (url == NULL || *url == '\0'))
	{
		if (!launch_store_exec(self->store, error, "DELETE FROM artwork WHERE item_id = ? AND kind = ?",
		                       LS_STR(item_id), LS_STR(kind_nick), NULL))
			return FALSE;
	}
	else if (!launch_store_exec(self->store, error,
	                            "INSERT INTO artwork (item_id, kind, path, url, source, updated_at)"
	                            " VALUES (?, ?, ?, ?, ?, ?) ON CONFLICT(item_id, kind) DO UPDATE SET"
	                            " path = excluded.path, url = excluded.url, source = excluded.source,"
	                            " updated_at = excluded.updated_at"
	                            " WHERE artwork.source != 'user' OR excluded.source = 'user'",
	                            LS_STR(item_id), LS_STR(kind_nick), LS_STR(path), LS_STR(url), LS_STR(source),
	                            LS_INT(launch_library_now()), NULL))
		return FALSE;
	launch_library_emit_records(self, item_id, "artwork");
	return TRUE;
}

static LaunchArtwork *
artwork_from_row(
	OrmRow *row
){
	LaunchArtwork *artwork;
	gint kind;

	artwork = g_new0(LaunchArtwork, 1);
	artwork->item_id = g_strdup(orm_row_get_string(row, 0));
	artwork->kind = launch_enum_from_nick(LAUNCH_TYPE_ARTWORK_KIND, orm_row_get_string(row, 1), &kind)
	                ? (LaunchArtworkKind)kind : LAUNCH_ARTWORK_ICON;
	artwork->path = g_strdup(orm_row_get_string(row, 2));
	artwork->url = g_strdup(orm_row_get_string(row, 3));
	artwork->source = g_strdup(orm_row_get_string(row, 4));
	artwork->updated = orm_row_get_integer(row, 5);
	return artwork;
}

/**
 * launch_library_get_artwork:
 * @self: a #LaunchLibrary
 * @item_id: an item id
 * @kind: which artwork
 *
 * Returns: (transfer full) (nullable): the artwork record
 */
LaunchArtwork *
launch_library_get_artwork(
	LaunchLibrary     *self,
	const gchar       *item_id,
	LaunchArtworkKind  kind
){
	g_autoptr(OrmResult) result = NULL;

	g_return_val_if_fail(LAUNCH_IS_LIBRARY(self), NULL);

	result = launch_store_query(self->store, NULL,
	                            "SELECT item_id, kind, path, url, source, updated_at FROM artwork"
	                            " WHERE item_id = ? AND kind = ?",
	                            LS_STR(item_id), LS_STR(launch_enum_to_nick(LAUNCH_TYPE_ARTWORK_KIND, kind)), NULL);
	if (result == NULL || !orm_result_next(result))
		return NULL;
	return artwork_from_row(orm_result_get_row(result));
}

/**
 * launch_library_list_artwork:
 * @self: a #LaunchLibrary
 * @item_id: an item id
 *
 * Returns: (transfer container) (element-type LaunchArtwork): free with g_ptr_array_unref(), which frees the elements; every artwork
 *   record of the item
 */
GPtrArray *
launch_library_list_artwork(
	LaunchLibrary *self,
	const gchar   *item_id
){
	g_autoptr(OrmResult) result = NULL;
	GPtrArray *out;

	g_return_val_if_fail(LAUNCH_IS_LIBRARY(self), NULL);

	out = g_ptr_array_new_with_free_func((GDestroyNotify)launch_artwork_free);
	result = launch_store_query(self->store, NULL,
	                            "SELECT item_id, kind, path, url, source, updated_at FROM artwork WHERE item_id = ?"
	                            " ORDER BY kind",
	                            LS_STR(item_id), NULL);
	while (result != NULL && orm_result_next(result))
		g_ptr_array_add(out, artwork_from_row(orm_result_get_row(result)));
	return out;
}

/**
 * launch_library_list_artwork_paths:
 * @self: a #LaunchLibrary
 * @kind: which artwork
 *
 * Every item's local file for @kind, in one query (for checks over the
 * whole library); items whose record has no local path are left out.
 *
 * Returns: (transfer full) (element-type utf8 utf8): item id to path
 */
GHashTable *
launch_library_list_artwork_paths(
	LaunchLibrary     *self,
	LaunchArtworkKind  kind
){
	g_autoptr(OrmResult) result = NULL;
	GHashTable *paths;

	g_return_val_if_fail(LAUNCH_IS_LIBRARY(self), NULL);

	paths = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
	result = launch_store_query(self->store, NULL,
	                            "SELECT item_id, path FROM artwork WHERE kind = ? AND path IS NOT NULL AND path != ''",
	                            LS_STR(launch_enum_to_nick(LAUNCH_TYPE_ARTWORK_KIND, kind)), NULL);
	while (result != NULL && orm_result_next(result))
	{
		OrmRow *row = orm_result_get_row(result);

		g_hash_table_insert(paths, g_strdup(orm_row_get_string(row, 0)), g_strdup(orm_row_get_string(row, 1)));
	}
	return paths;
}

/* -- collections --------------------------------------------------------------------- */

gboolean
launch_library_load_collections(
	LaunchLibrary  *self,
	GError        **error
){
	g_autoptr(OrmResult) result = NULL;
	g_autoptr(GPtrArray) fresh = NULL;

	result = launch_store_query(self->store, error,
	                            "SELECT id, name, description, icon, query, position FROM collections"
	                            " ORDER BY position, name",
	                            NULL);
	if (result == NULL)
		return FALSE;
	fresh = g_ptr_array_new_with_free_func(g_object_unref);
	while (orm_result_next(result))
	{
		OrmRow *row = orm_result_get_row(result);
		LaunchCollection *collection;

		/* reuse the object a view may hold */
		collection = launch_library_get_collection(self, orm_row_get_string(row, 0));
		collection = collection != NULL ? g_object_ref(collection) : launch_collection_new(orm_row_get_string(row, 1), NULL);
		launch_collection_load_id(collection, orm_row_get_string(row, 0));
		launch_collection_set_name(collection, orm_row_get_string(row, 1));
		launch_collection_set_description(collection, orm_row_get_string(row, 2));
		launch_collection_set_icon(collection, orm_row_get_string(row, 3));
		launch_collection_set_query(collection, orm_row_get_string(row, 4));
		launch_collection_set_position(collection, (gint)orm_row_get_integer(row, 5));
		g_ptr_array_add(fresh, collection);
	}
	g_list_store_splice(self->collections, 0, g_list_model_get_n_items(G_LIST_MODEL(self->collections)),
	                    fresh->pdata, fresh->len);
	return TRUE;
}

/**
 * launch_library_get_collections:
 * @self: a #LaunchLibrary
 *
 * Returns: (transfer none): a #GListModel of #LaunchCollection, in
 *   sidebar order
 */
GListModel *
launch_library_get_collections(
	LaunchLibrary *self
){
	g_return_val_if_fail(LAUNCH_IS_LIBRARY(self), NULL);
	return G_LIST_MODEL(self->collections);
}

/**
 * launch_library_get_collection:
 * @self: a #LaunchLibrary
 * @id_or_name: a collection id or name (case-insensitive)
 *
 * Returns: (transfer none) (nullable): the collection
 */
LaunchCollection *
launch_library_get_collection(
	LaunchLibrary *self,
	const gchar   *id_or_name
){
	guint i;
	guint n;

	g_return_val_if_fail(LAUNCH_IS_LIBRARY(self), NULL);

	if (id_or_name == NULL)
		return NULL;
	n = g_list_model_get_n_items(G_LIST_MODEL(self->collections));
	for (i = 0; i < n; i++)
	{
		g_autoptr(LaunchCollection) collection = g_list_model_get_item(G_LIST_MODEL(self->collections), i);

		if (g_strcmp0(launch_collection_get_id(collection), id_or_name) == 0 ||
		    g_ascii_strcasecmp(launch_collection_get_name(collection), id_or_name) == 0)
			return collection; /* the store keeps it alive */
	}
	return NULL;
}

/**
 * launch_library_save_collection:
 * @self: a #LaunchLibrary
 * @collection: a new collection or one from launch_library_get_collections()
 * @error: return location for a #GError
 *
 * Inserts or updates a collection.  Names are unique
 * (%LAUNCH_ERROR_CONFLICT).
 *
 * Returns: %TRUE on success
 */
gboolean
launch_library_save_collection(
	LaunchLibrary     *self,
	LaunchCollection  *collection,
	GError           **error
){
	const gchar *name;

	g_return_val_if_fail(LAUNCH_IS_LIBRARY(self), FALSE);
	g_return_val_if_fail(LAUNCH_IS_COLLECTION(collection), FALSE);

	name = launch_collection_get_name(collection);
	if (*name == '\0')
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID, "a collection needs a name");
		return FALSE;
	}
	if (launch_collection_get_id(collection) == NULL)
	{
		g_autofree gchar *id = g_uuid_string_random();

		if (!launch_store_exec(self->store, error,
		                       "INSERT INTO collections (id, name, description, icon, query, position, created_at)"
		                       " VALUES (?, ?, ?, ?, ?, ?, ?)",
		                       LS_STR(id), LS_STR(name), LS_STR(launch_collection_get_description(collection)),
		                       LS_STR(launch_collection_get_icon(collection)),
		                       LS_STR(launch_collection_get_query(collection)),
		                       LS_INT(launch_collection_get_position(collection)), LS_INT(launch_library_now()), NULL))
			return FALSE;
		launch_collection_load_id(collection, id);
	}
	else if (!launch_store_exec(self->store, error,
	                            "UPDATE collections SET name = ?, description = ?, icon = ?, query = ?, position = ?"
	                            " WHERE id = ?",
	                            LS_STR(name), LS_STR(launch_collection_get_description(collection)),
	                            LS_STR(launch_collection_get_icon(collection)),
	                            LS_STR(launch_collection_get_query(collection)),
	                            LS_INT(launch_collection_get_position(collection)),
	                            LS_STR(launch_collection_get_id(collection)), NULL))
		return FALSE;

	if (!launch_library_load_collections(self, error))
		return FALSE;
	g_signal_emit(self, launch_library_signals[LAUNCH_LIBRARY_SIGNAL_COLLECTIONS_CHANGED], 0);
	return TRUE;
}

/* NOT_FOUND unless @collection_id names a collection */
static gboolean
require_collection(
	LaunchLibrary  *self,
	const gchar    *collection_id,
	GError        **error
){
	LaunchCollection *collection;

	collection = launch_library_get_collection(self, collection_id);
	if (collection != NULL && g_strcmp0(launch_collection_get_id(collection), collection_id) == 0)
		return TRUE;
	g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NOT_FOUND, "no collection with id \"%s\"",
	            collection_id != NULL ? collection_id : "");
	return FALSE;
}

/**
 * launch_library_remove_collection:
 * @self: a #LaunchLibrary
 * @collection_id: a collection id
 * @error: return location for a #GError
 *
 * Removes the collection (its items stay in the library).
 *
 * Returns: %TRUE on success
 */
gboolean
launch_library_remove_collection(
	LaunchLibrary  *self,
	const gchar    *collection_id,
	GError        **error
){
	g_return_val_if_fail(LAUNCH_IS_LIBRARY(self), FALSE);

	if (!require_collection(self, collection_id, error) ||
	    !launch_store_exec(self->store, error, "DELETE FROM collections WHERE id = ?", LS_STR(collection_id), NULL) ||
	    !launch_library_load_collections(self, error))
		return FALSE;
	g_signal_emit(self, launch_library_signals[LAUNCH_LIBRARY_SIGNAL_COLLECTIONS_CHANGED], 0);
	return TRUE;
}

/**
 * launch_library_add_to_collection:
 * @self: a #LaunchLibrary
 * @collection_id: a manual collection's id
 * @item_id: an item id
 * @error: return location for a #GError
 *
 * Smart collections have no members to add: %LAUNCH_ERROR_INVALID.
 *
 * Returns: %TRUE on success (also when already a member)
 */
gboolean
launch_library_add_to_collection(
	LaunchLibrary  *self,
	const gchar    *collection_id,
	const gchar    *item_id,
	GError        **error
){
	g_return_val_if_fail(LAUNCH_IS_LIBRARY(self), FALSE);

	if (!require_collection(self, collection_id, error) || !launch_library_require_item(self, item_id, error))
		return FALSE;
	if (launch_collection_is_smart(launch_library_get_collection(self, collection_id)))
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID, "a smart collection is defined by its query");
		return FALSE;
	}
	if (!launch_store_exec(self->store, error,
	                       "INSERT OR IGNORE INTO collection_items (collection_id, item_id, position)"
	                       " SELECT ?, ?, coalesce(max(position) + 1, 0) FROM collection_items WHERE collection_id = ?",
	                       LS_STR(collection_id), LS_STR(item_id), LS_STR(collection_id), NULL))
		return FALSE;
	launch_library_emit_records(self, item_id, "collections");
	g_signal_emit(self, launch_library_signals[LAUNCH_LIBRARY_SIGNAL_COLLECTIONS_CHANGED], 0);
	return TRUE;
}

/**
 * launch_library_remove_from_collection:
 * @self: a #LaunchLibrary
 * @collection_id: a collection id
 * @item_id: an item id
 * @error: return location for a #GError
 *
 * Returns: %TRUE on success (also when not a member)
 */
gboolean
launch_library_remove_from_collection(
	LaunchLibrary  *self,
	const gchar    *collection_id,
	const gchar    *item_id,
	GError        **error
){
	g_return_val_if_fail(LAUNCH_IS_LIBRARY(self), FALSE);

	if (!require_collection(self, collection_id, error) ||
	    !launch_store_exec(self->store, error,
	                       "DELETE FROM collection_items WHERE collection_id = ? AND item_id = ?",
	                       LS_STR(collection_id), LS_STR(item_id), NULL))
		return FALSE;
	launch_library_emit_records(self, item_id, "collections");
	g_signal_emit(self, launch_library_signals[LAUNCH_LIBRARY_SIGNAL_COLLECTIONS_CHANGED], 0);
	return TRUE;
}

/**
 * launch_library_list_collection_items:
 * @self: a #LaunchLibrary
 * @collection_id: a collection id
 * @error: return location for a #GError
 *
 * The members of a collection: a manual one's in the order they were
 * added; a smart one's from running its LQL query now (see
 * launch_query_items()), which fails with %LAUNCH_ERROR_INVALID when the
 * query does not parse or has no `id` column.
 *
 * Returns: (transfer full) (nullable): a #GListModel of #LaunchItem in
 *   collection order
 */
GListModel *
launch_library_list_collection_items(
	LaunchLibrary  *self,
	const gchar    *collection_id,
	GError        **error
){
	g_autoptr(OrmResult) result = NULL;
	LaunchCollection *collection;
	GListStore *store;

	g_return_val_if_fail(LAUNCH_IS_LIBRARY(self), NULL);

	if (!require_collection(self, collection_id, error))
		return NULL;
	collection = launch_library_get_collection(self, collection_id);
	if (launch_collection_is_smart(collection))
		return launch_query_items(self, launch_collection_get_query(collection), error);
	result = launch_store_query(self->store, error,
	                            "SELECT item_id FROM collection_items WHERE collection_id = ? ORDER BY position",
	                            LS_STR(collection_id), NULL);
	if (result == NULL)
		return NULL;
	store = g_list_store_new(LAUNCH_TYPE_ITEM);
	while (orm_result_next(result))
	{
		LaunchItem *item = launch_library_get_item_by_id(self, orm_row_get_string(orm_result_get_row(result), 0));

		if (item != NULL)
			g_list_store_append(store, item);
	}
	return G_LIST_MODEL(store);
}
