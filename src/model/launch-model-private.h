/* launch-model-private.h - library-internal access to the model types
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Used by the store and the library to fill objects from rows without
 * marking user edits.  Not installed, not in the GIR.
 */

#ifndef LAUNCH_MODEL_PRIVATE_H
#define LAUNCH_MODEL_PRIVATE_H

#include "librelaunch.h"

G_BEGIN_DECLS

/* -- items -- */

gboolean
launch_item_load(
	LaunchItem          *self,
	const gchar         *id,
	const gchar         *title,
	const gchar         *sort_title,
	LaunchItemKind       kind,
	const gchar         *provider,
	const gchar         *provider_ref,
	const gchar         *icon,
	const gchar         *description,
	gboolean             favorite,
	gboolean             hidden,
	guint                rating,
	LaunchItemStatus     status,
	gint64               added,
	gint64               updated,
	gint64               last_played,
	gint64               playtime,
	guint                launch_count,
	gint64               version,
	const gchar * const *user_fields
);

gboolean
launch_item_load_tags(
	LaunchItem          *self,
	const gchar * const *tags
);

gchar **
launch_item_take_edited(
	LaunchItem *self
);

gboolean
launch_item_apply_scanned(
	LaunchItem     *self,
	const gchar    *title,
	LaunchItemKind  kind,
	const gchar    *icon,
	const gchar    *description
);

/* -- profiles -- */

typedef enum
{
	LAUNCH_PROFILE_NAME,
	LAUNCH_PROFILE_COMMAND,
	LAUNCH_PROFILE_WORKING_DIR,
	LAUNCH_PROFILE_RUNNER,
	LAUNCH_PROFILE_SANDBOX,
	LAUNCH_PROFILE_GPU,
	LAUNCH_PROFILE_PRE_LAUNCH,
	LAUNCH_PROFILE_POST_EXIT,
	LAUNCH_PROFILE_VIA_ITEM,
	LAUNCH_PROFILE_PROVIDER_DATA,
	LAUNCH_PROFILE_N_TEXT
} LaunchProfileTextField;

typedef enum
{
	LAUNCH_PROFILE_ARGS,
	LAUNCH_PROFILE_ENV,
	LAUNCH_PROFILE_WRAPPERS,
	LAUNCH_PROFILE_N_LISTS
} LaunchProfileListField;

void
launch_profile_set_text(
	LaunchProfile          *self,
	LaunchProfileTextField  field,
	const gchar            *value
);

void
launch_profile_set_list(
	LaunchProfile          *self,
	LaunchProfileListField  field,
	const gchar * const    *value
);

const gchar *
launch_profile_get_text(
	LaunchProfile          *self,
	LaunchProfileTextField  field
);

const gchar * const *
launch_profile_get_list(
	LaunchProfile          *self,
	LaunchProfileListField  field
);

void
launch_profile_load_identity(
	LaunchProfile *self,
	const gchar   *id,
	const gchar   *item_id,
	gint64         version,
	gboolean       is_default,
	gint           position
);

/* -- collections -- */

void
launch_collection_load_id(
	LaunchCollection *self,
	const gchar      *id
);

G_END_DECLS

#endif /* LAUNCH_MODEL_PRIVATE_H */
