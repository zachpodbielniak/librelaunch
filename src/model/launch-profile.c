/* launch-profile.c - one way of launching an item
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#include "librelaunch.h"
#include "model/launch-model-private.h"

/**
 * LaunchProfile:
 *
 * A named way of launching an item: an item has one or more profiles and
 * one of them is its default.  A profile can override the provider's
 * command and add arguments, environment variables (`KEY=VALUE`), a
 * working directory, an ordered list of wrappers (`gamemode`, `mangohud`,
 * `gamescope -W 2560 -H 1440 -f`, any prefix command), a runner
 * (`wine:<id>`, `proton:<id>`, `umu:<id>`), a sandbox (`bwrap`,
 * `firejail`, `podman:<image>`), a GPU choice (`dgpu`), shell commands to
 * run before launching and after exit, and another item to launch
 * through (`via-item`: an emulator for a ROM).  `provider-data` is opaque
 * text the provider keeps (build options of a source build, an emulator
 * core).
 *
 * Profiles are persisted with launch_library_save_profile().
 */
struct _LaunchProfile
{
	GObject   parent_instance;

	gchar    *id;
	gchar    *item_id;
	gint64    version;
	gboolean  is_default;
	gint      position;
	gchar    *text[LAUNCH_PROFILE_N_TEXT];
	gchar   **lists[LAUNCH_PROFILE_N_LISTS];
};

G_DEFINE_FINAL_TYPE(LaunchProfile, launch_profile, G_TYPE_OBJECT)

/* the property names of the text and list fields, in enum order */
static const gchar *text_names[LAUNCH_PROFILE_N_TEXT] = {
	"name", "command", "working-dir", "runner", "sandbox", "gpu", "pre-launch", "post-exit", "via-item",
	"provider-data"
};
static const gchar *list_names[LAUNCH_PROFILE_N_LISTS] = { "args", "env", "wrappers" };

enum
{
	PROP_0,
	PROP_ID,
	PROP_ITEM_ID,
	PROP_VERSION,
	PROP_IS_DEFAULT,
	PROP_POSITION,
	PROP_TEXT_FIRST,
	PROP_LIST_FIRST = PROP_TEXT_FIRST + LAUNCH_PROFILE_N_TEXT,
	N_PROPS = PROP_LIST_FIRST + LAUNCH_PROFILE_N_LISTS
};

static GParamSpec *props[N_PROPS];

static void
launch_profile_finalize(
	GObject *object
){
	LaunchProfile *self;
	guint i;

	self = LAUNCH_PROFILE(object);
	g_free(self->id);
	g_free(self->item_id);
	for (i = 0; i < LAUNCH_PROFILE_N_TEXT; i++)
		g_free(self->text[i]);
	for (i = 0; i < LAUNCH_PROFILE_N_LISTS; i++)
		g_strfreev(self->lists[i]);
	G_OBJECT_CLASS(launch_profile_parent_class)->finalize(object);
}

static void
launch_profile_get_property(
	GObject    *object,
	guint       prop_id,
	GValue     *value,
	GParamSpec *pspec
){
	LaunchProfile *self;

	self = LAUNCH_PROFILE(object);
	if (prop_id >= PROP_TEXT_FIRST && prop_id < PROP_LIST_FIRST)
	{
		g_value_set_string(value, self->text[prop_id - PROP_TEXT_FIRST]);
		return;
	}
	if (prop_id >= PROP_LIST_FIRST && prop_id < N_PROPS)
	{
		g_value_set_boxed(value, self->lists[prop_id - PROP_LIST_FIRST]);
		return;
	}
	switch (prop_id)
	{
	case PROP_ID:         g_value_set_string(value, self->id); break;
	case PROP_ITEM_ID:    g_value_set_string(value, self->item_id); break;
	case PROP_VERSION:    g_value_set_int64(value, self->version); break;
	case PROP_IS_DEFAULT: g_value_set_boolean(value, self->is_default); break;
	case PROP_POSITION:   g_value_set_int(value, self->position); break;
	default:
		G_OBJECT_WARN_INVALID_PROPERTY_ID(object, prop_id, pspec);
	}
}

static void
launch_profile_set_property(
	GObject      *object,
	guint         prop_id,
	const GValue *value,
	GParamSpec   *pspec
){
	LaunchProfile *self;

	self = LAUNCH_PROFILE(object);
	if (prop_id >= PROP_TEXT_FIRST && prop_id < PROP_LIST_FIRST)
	{
		launch_profile_set_text(self, prop_id - PROP_TEXT_FIRST, g_value_get_string(value));
		return;
	}
	if (prop_id >= PROP_LIST_FIRST && prop_id < N_PROPS)
	{
		launch_profile_set_list(self, prop_id - PROP_LIST_FIRST, g_value_get_boxed(value));
		return;
	}
	if (prop_id == PROP_POSITION)
	{
		launch_profile_set_position(self, g_value_get_int(value));
		return;
	}
	G_OBJECT_WARN_INVALID_PROPERTY_ID(object, prop_id, pspec);
}

static void
launch_profile_class_init(
	LaunchProfileClass *klass
){
	GObjectClass *object_class;
	const GParamFlags ro = G_PARAM_READABLE | G_PARAM_STATIC_STRINGS;
	const GParamFlags rw = G_PARAM_READWRITE | G_PARAM_EXPLICIT_NOTIFY | G_PARAM_STATIC_STRINGS;
	guint i;

	object_class = G_OBJECT_CLASS(klass);
	object_class->finalize = launch_profile_finalize;
	object_class->get_property = launch_profile_get_property;
	object_class->set_property = launch_profile_set_property;

	/**
	 * LaunchProfile:id:
	 *
	 * The stable identifier, assigned when the profile is first saved.
	 */
	props[PROP_ID] = g_param_spec_string("id", NULL, NULL, NULL, ro);
	/**
	 * LaunchProfile:item-id:
	 *
	 * The item the profile belongs to.
	 */
	props[PROP_ITEM_ID] = g_param_spec_string("item-id", NULL, NULL, NULL, ro);
	/**
	 * LaunchProfile:version:
	 *
	 * The stored version (optimistic locking).
	 */
	props[PROP_VERSION] = g_param_spec_int64("version", NULL, NULL, 0, G_MAXINT64, 0, ro);
	/**
	 * LaunchProfile:is-default:
	 *
	 * Whether this is the item's default profile.
	 */
	props[PROP_IS_DEFAULT] = g_param_spec_boolean("is-default", NULL, NULL, FALSE, ro);
	/**
	 * LaunchProfile:position:
	 *
	 * The order among the item's profiles.
	 */
	props[PROP_POSITION] = g_param_spec_int("position", NULL, NULL, 0, G_MAXINT, 0, rw);
	for (i = 0; i < LAUNCH_PROFILE_N_TEXT; i++)
		props[PROP_TEXT_FIRST + i] = g_param_spec_string(text_names[i], NULL, NULL, "", rw);
	for (i = 0; i < LAUNCH_PROFILE_N_LISTS; i++)
		props[PROP_LIST_FIRST + i] = g_param_spec_boxed(list_names[i], NULL, NULL, G_TYPE_STRV, rw);
	g_object_class_install_properties(object_class, N_PROPS, props);
}

static void
launch_profile_init(
	LaunchProfile *self
){
	guint i;

	for (i = 0; i < LAUNCH_PROFILE_N_TEXT; i++)
		self->text[i] = g_strdup("");
	for (i = 0; i < LAUNCH_PROFILE_N_LISTS; i++)
		self->lists[i] = g_new0(gchar *, 1);
}

/* -- library-private ----------------------------------------------------- */

/* sets a text field, notifying when it changed */
void
launch_profile_set_text(
	LaunchProfile         *self,
	LaunchProfileTextField field,
	const gchar           *value
){
	if (value == NULL)
		value = "";
	if (g_strcmp0(self->text[field], value) == 0)
		return;
	g_free(self->text[field]);
	self->text[field] = g_strdup(value);
	g_object_notify_by_pspec(G_OBJECT(self), props[PROP_TEXT_FIRST + field]);
}

/* sets a list field (copied; NULL is empty), notifying when it changed */
void
launch_profile_set_list(
	LaunchProfile         *self,
	LaunchProfileListField field,
	const gchar * const   *value
){
	static const gchar * const empty[] = { NULL };

	if (value == NULL)
		value = empty;
	if (g_strv_equal((const gchar * const *)self->lists[field], value))
		return;
	g_strfreev(self->lists[field]);
	self->lists[field] = g_strdupv((gchar **)value);
	g_object_notify_by_pspec(G_OBJECT(self), props[PROP_LIST_FIRST + field]);
}

const gchar *
launch_profile_get_text(
	LaunchProfile         *self,
	LaunchProfileTextField field
){
	return self->text[field];
}

const gchar * const *
launch_profile_get_list(
	LaunchProfile         *self,
	LaunchProfileListField field
){
	return (const gchar * const *)self->lists[field];
}

/* identity and bookkeeping from storage */
void
launch_profile_load_identity(
	LaunchProfile *self,
	const gchar   *id,
	const gchar   *item_id,
	gint64         version,
	gboolean       is_default,
	gint           position
){
	GObject *object;

	object = G_OBJECT(self);
	g_object_freeze_notify(object);
	if (g_strcmp0(self->id, id) != 0)
	{
		g_free(self->id);
		self->id = g_strdup(id);
		g_object_notify_by_pspec(object, props[PROP_ID]);
	}
	if (g_strcmp0(self->item_id, item_id) != 0)
	{
		g_free(self->item_id);
		self->item_id = g_strdup(item_id);
		g_object_notify_by_pspec(object, props[PROP_ITEM_ID]);
	}
	if (self->version != version)
	{
		self->version = version;
		g_object_notify_by_pspec(object, props[PROP_VERSION]);
	}
	if (self->is_default != !!is_default)
	{
		self->is_default = !!is_default;
		g_object_notify_by_pspec(object, props[PROP_IS_DEFAULT]);
	}
	if (self->position != position)
	{
		self->position = position;
		g_object_notify_by_pspec(object, props[PROP_POSITION]);
	}
	g_object_thaw_notify(object);
}

/* -- public ---------------------------------------------------------------- */

/**
 * launch_profile_new:
 * @name: the profile's name ("Default", "gamescope 1440p")
 *
 * A new, unsaved profile.  Attach it to an item with
 * launch_library_save_profile().
 *
 * Returns: (transfer full): the profile
 */
LaunchProfile *
launch_profile_new(
	const gchar *name
){
	LaunchProfile *self;

	self = g_object_new(LAUNCH_TYPE_PROFILE, NULL);
	launch_profile_set_text(self, LAUNCH_PROFILE_NAME, name != NULL ? name : "Default");
	return self;
}

/**
 * launch_profile_copy:
 * @self: a #LaunchProfile
 *
 * Returns: (transfer full): a detached copy with the same id and version
 */
LaunchProfile *
launch_profile_copy(
	LaunchProfile *self
){
	LaunchProfile *copy;
	guint i;

	g_return_val_if_fail(LAUNCH_IS_PROFILE(self), NULL);

	copy = g_object_new(LAUNCH_TYPE_PROFILE, NULL);
	launch_profile_load_identity(copy, self->id, self->item_id, self->version, self->is_default, self->position);
	for (i = 0; i < LAUNCH_PROFILE_N_TEXT; i++)
		launch_profile_set_text(copy, i, self->text[i]);
	for (i = 0; i < LAUNCH_PROFILE_N_LISTS; i++)
		launch_profile_set_list(copy, i, (const gchar * const *)self->lists[i]);
	return copy;
}

/**
 * launch_profile_get_id:
 * @self: a #LaunchProfile
 *
 * Returns: (transfer none) (nullable): the id, %NULL until saved
 */
const gchar *
launch_profile_get_id(
	LaunchProfile *self
){
	g_return_val_if_fail(LAUNCH_IS_PROFILE(self), NULL);
	return self->id;
}

/**
 * launch_profile_get_item_id:
 * @self: a #LaunchProfile
 *
 * Returns: (transfer none) (nullable): the owning item's id
 */
const gchar *
launch_profile_get_item_id(
	LaunchProfile *self
){
	g_return_val_if_fail(LAUNCH_IS_PROFILE(self), NULL);
	return self->item_id;
}

/**
 * launch_profile_get_version:
 * @self: a #LaunchProfile
 *
 * Returns: the stored version (0 until saved)
 */
gint64
launch_profile_get_version(
	LaunchProfile *self
){
	g_return_val_if_fail(LAUNCH_IS_PROFILE(self), 0);
	return self->version;
}

/**
 * launch_profile_get_is_default:
 * @self: a #LaunchProfile
 *
 * Returns: whether this is its item's default profile
 */
gboolean
launch_profile_get_is_default(
	LaunchProfile *self
){
	g_return_val_if_fail(LAUNCH_IS_PROFILE(self), FALSE);
	return self->is_default;
}

/**
 * launch_profile_get_position:
 * @self: a #LaunchProfile
 *
 * Returns: the order among the item's profiles
 */
gint
launch_profile_get_position(
	LaunchProfile *self
){
	g_return_val_if_fail(LAUNCH_IS_PROFILE(self), 0);
	return self->position;
}

/**
 * launch_profile_set_position:
 * @self: a #LaunchProfile
 * @position: the order among the item's profiles
 */
void
launch_profile_set_position(
	LaunchProfile *self,
	gint           position
){
	g_return_if_fail(LAUNCH_IS_PROFILE(self));

	position = MAX(position, 0);
	if (self->position == position)
		return;
	self->position = position;
	g_object_notify_by_pspec(G_OBJECT(self), props[PROP_POSITION]);
}

/*
 * The text and list accessors are all alike; these macros write them.
 * Each gets its documentation comment right above, for GI.
 */
#define TEXT_ACCESSORS(name, FIELD) \
	const gchar * \
	launch_profile_get_##name( \
		LaunchProfile *self \
	){ \
		g_return_val_if_fail(LAUNCH_IS_PROFILE(self), NULL); \
		return self->text[FIELD]; \
	} \
	void \
	launch_profile_set_##name( \
		LaunchProfile *self, \
		const gchar   *value \
	){ \
		g_return_if_fail(LAUNCH_IS_PROFILE(self)); \
		launch_profile_set_text(self, FIELD, value); \
	}

#define LIST_ACCESSORS(name, FIELD) \
	const gchar * const * \
	launch_profile_get_##name( \
		LaunchProfile *self \
	){ \
		g_return_val_if_fail(LAUNCH_IS_PROFILE(self), NULL); \
		return (const gchar * const *)self->lists[FIELD]; \
	} \
	void \
	launch_profile_set_##name( \
		LaunchProfile       *self, \
		const gchar * const *value \
	){ \
		g_return_if_fail(LAUNCH_IS_PROFILE(self)); \
		launch_profile_set_list(self, FIELD, value); \
	}

/**
 * launch_profile_get_name:
 * @self: a #LaunchProfile
 *
 * Returns: (transfer none): the profile's name
 */
/**
 * launch_profile_set_name:
 * @self: a #LaunchProfile
 * @value: the new name
 */
TEXT_ACCESSORS(name, LAUNCH_PROFILE_NAME)

/**
 * launch_profile_get_command:
 * @self: a #LaunchProfile
 *
 * Returns: (transfer none): a command line replacing the provider's
 *   command (shell quoting rules, not run through a shell); empty uses
 *   the provider's
 */
/**
 * launch_profile_set_command:
 * @self: a #LaunchProfile
 * @value: the command line, or empty for the provider's
 */
TEXT_ACCESSORS(command, LAUNCH_PROFILE_COMMAND)

/**
 * launch_profile_get_working_dir:
 * @self: a #LaunchProfile
 *
 * Returns: (transfer none): the working directory (empty: provider's)
 */
/**
 * launch_profile_set_working_dir:
 * @self: a #LaunchProfile
 * @value: the working directory
 */
TEXT_ACCESSORS(working_dir, LAUNCH_PROFILE_WORKING_DIR)

/**
 * launch_profile_get_runner:
 * @self: a #LaunchProfile
 *
 * Returns: (transfer none): the runner ("wine:ID", "proton:ID", "umu:ID")
 *   or empty
 */
/**
 * launch_profile_set_runner:
 * @self: a #LaunchProfile
 * @value: the runner
 */
TEXT_ACCESSORS(runner, LAUNCH_PROFILE_RUNNER)

/**
 * launch_profile_get_sandbox:
 * @self: a #LaunchProfile
 *
 * Returns: (transfer none): the sandbox ("bwrap", "firejail",
 *   "podman:IMAGE") or empty
 */
/**
 * launch_profile_set_sandbox:
 * @self: a #LaunchProfile
 * @value: the sandbox
 */
TEXT_ACCESSORS(sandbox, LAUNCH_PROFILE_SANDBOX)

/**
 * launch_profile_get_gpu:
 * @self: a #LaunchProfile
 *
 * Returns: (transfer none): "dgpu" to prefer the discrete GPU, or empty
 */
/**
 * launch_profile_set_gpu:
 * @self: a #LaunchProfile
 * @value: the GPU choice
 */
TEXT_ACCESSORS(gpu, LAUNCH_PROFILE_GPU)

/**
 * launch_profile_get_pre_launch:
 * @self: a #LaunchProfile
 *
 * Returns: (transfer none): a shell command run before launching
 */
/**
 * launch_profile_set_pre_launch:
 * @self: a #LaunchProfile
 * @value: the shell command
 */
TEXT_ACCESSORS(pre_launch, LAUNCH_PROFILE_PRE_LAUNCH)

/**
 * launch_profile_get_post_exit:
 * @self: a #LaunchProfile
 *
 * Returns: (transfer none): a shell command run after the session ends
 */
/**
 * launch_profile_set_post_exit:
 * @self: a #LaunchProfile
 * @value: the shell command
 */
TEXT_ACCESSORS(post_exit, LAUNCH_PROFILE_POST_EXIT)

/**
 * launch_profile_get_via_item:
 * @self: a #LaunchProfile
 *
 * Returns: (transfer none): the id of an item to launch this one through
 *   (an emulator), or empty
 */
/**
 * launch_profile_set_via_item:
 * @self: a #LaunchProfile
 * @value: the item id
 */
TEXT_ACCESSORS(via_item, LAUNCH_PROFILE_VIA_ITEM)

/**
 * launch_profile_get_provider_data:
 * @self: a #LaunchProfile
 *
 * Returns: (transfer none): opaque provider data (build options, a core)
 */
/**
 * launch_profile_set_provider_data:
 * @self: a #LaunchProfile
 * @value: the provider data
 */
TEXT_ACCESSORS(provider_data, LAUNCH_PROFILE_PROVIDER_DATA)

/**
 * launch_profile_get_args:
 * @self: a #LaunchProfile
 *
 * Returns: (transfer none) (array zero-terminated=1): extra arguments
 */
/**
 * launch_profile_set_args:
 * @self: a #LaunchProfile
 * @value: (array zero-terminated=1) (nullable): extra arguments
 */
LIST_ACCESSORS(args, LAUNCH_PROFILE_ARGS)

/**
 * launch_profile_get_env:
 * @self: a #LaunchProfile
 *
 * Returns: (transfer none) (array zero-terminated=1): `KEY=VALUE`
 *   environment entries
 */
/**
 * launch_profile_set_env:
 * @self: a #LaunchProfile
 * @value: (array zero-terminated=1) (nullable): `KEY=VALUE` entries
 */
LIST_ACCESSORS(env, LAUNCH_PROFILE_ENV)

/**
 * launch_profile_get_wrappers:
 * @self: a #LaunchProfile
 *
 * Returns: (transfer none) (array zero-terminated=1): wrappers in order
 */
/**
 * launch_profile_set_wrappers:
 * @self: a #LaunchProfile
 * @value: (array zero-terminated=1) (nullable): wrappers in order
 */
LIST_ACCESSORS(wrappers, LAUNCH_PROFILE_WRAPPERS)
