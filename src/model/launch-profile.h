/* launch-profile.h - one way of launching an item
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#ifndef LAUNCH_PROFILE_H
#define LAUNCH_PROFILE_H

#if !defined(LAUNCH_INSIDE) && !defined(LAUNCH_COMPILATION)
#error "Only <librelaunch.h> can be included directly."
#endif

#include <glib-object.h>
#include "core/launch-types.h"

G_BEGIN_DECLS

#define LAUNCH_TYPE_PROFILE (launch_profile_get_type ())
G_DECLARE_FINAL_TYPE(LaunchProfile, launch_profile, LAUNCH, PROFILE, GObject)

LaunchProfile *
launch_profile_new(
	const gchar *name
);

LaunchProfile *
launch_profile_copy(
	LaunchProfile *self
);

const gchar *
launch_profile_get_id(
	LaunchProfile *self
);

const gchar *
launch_profile_get_item_id(
	LaunchProfile *self
);

gint64
launch_profile_get_version(
	LaunchProfile *self
);

gboolean
launch_profile_get_is_default(
	LaunchProfile *self
);

gint
launch_profile_get_position(
	LaunchProfile *self
);

void
launch_profile_set_position(
	LaunchProfile *self,
	gint           position
);

/* text fields */
const gchar *
launch_profile_get_name(
	LaunchProfile *self
);

void
launch_profile_set_name(
	LaunchProfile *self,
	const gchar   *value
);

const gchar *
launch_profile_get_command(
	LaunchProfile *self
);

void
launch_profile_set_command(
	LaunchProfile *self,
	const gchar   *value
);

const gchar *
launch_profile_get_working_dir(
	LaunchProfile *self
);

void
launch_profile_set_working_dir(
	LaunchProfile *self,
	const gchar   *value
);

const gchar *
launch_profile_get_runner(
	LaunchProfile *self
);

void
launch_profile_set_runner(
	LaunchProfile *self,
	const gchar   *value
);

const gchar *
launch_profile_get_sandbox(
	LaunchProfile *self
);

void
launch_profile_set_sandbox(
	LaunchProfile *self,
	const gchar   *value
);

const gchar *
launch_profile_get_gpu(
	LaunchProfile *self
);

void
launch_profile_set_gpu(
	LaunchProfile *self,
	const gchar   *value
);

const gchar *
launch_profile_get_pre_launch(
	LaunchProfile *self
);

void
launch_profile_set_pre_launch(
	LaunchProfile *self,
	const gchar   *value
);

const gchar *
launch_profile_get_post_exit(
	LaunchProfile *self
);

void
launch_profile_set_post_exit(
	LaunchProfile *self,
	const gchar   *value
);

const gchar *
launch_profile_get_via_item(
	LaunchProfile *self
);

void
launch_profile_set_via_item(
	LaunchProfile *self,
	const gchar   *value
);

const gchar *
launch_profile_get_provider_data(
	LaunchProfile *self
);

void
launch_profile_set_provider_data(
	LaunchProfile *self,
	const gchar   *value
);

/* list fields */
const gchar * const *
launch_profile_get_args(
	LaunchProfile *self
);

void
launch_profile_set_args(
	LaunchProfile       *self,
	const gchar * const *value
);

const gchar * const *
launch_profile_get_env(
	LaunchProfile *self
);

void
launch_profile_set_env(
	LaunchProfile       *self,
	const gchar * const *value
);

const gchar * const *
launch_profile_get_wrappers(
	LaunchProfile *self
);

void
launch_profile_set_wrappers(
	LaunchProfile       *self,
	const gchar * const *value
);

G_END_DECLS

#endif /* LAUNCH_PROFILE_H */
