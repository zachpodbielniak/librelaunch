/* launch-gowl.h - placing launched windows under the gowl compositor
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#ifndef LAUNCH_GOWL_H
#define LAUNCH_GOWL_H

#if !defined(LAUNCH_INSIDE) && !defined(LAUNCH_COMPILATION)
#error "Only <librelaunch.h> can be included directly."
#endif

#include <gio/gio.h>
#include "core/launch-types.h"

G_BEGIN_DECLS

/**
 * LaunchGowlRule:
 * @tag: the tag (1-31) the item's windows go on; 0 leaves them
 * @monitor: (nullable): the output they go to
 * @fullscreen: make them full screen
 * @floating: float them
 * @set_fullscreen: whether @fullscreen was set (else the default applies)
 * @set_floating: whether @floating was set
 *
 * Where an item's windows go under gowl.
 */
typedef struct
{
	gint      tag;
	gchar    *monitor;
	gboolean  fullscreen;
	gboolean  floating;
	gboolean  set_fullscreen;
	gboolean  set_floating;
} LaunchGowlRule;

#define LAUNCH_TYPE_GOWL_RULE (launch_gowl_rule_get_type ())
GType
launch_gowl_rule_get_type(
	void
) G_GNUC_CONST;

LaunchGowlRule *
launch_gowl_rule_copy(
	const LaunchGowlRule *rule
);

void
launch_gowl_rule_free(
	LaunchGowlRule *rule
);

G_DEFINE_AUTOPTR_CLEANUP_FUNC(LaunchGowlRule, launch_gowl_rule_free)

#define LAUNCH_TYPE_GOWL (launch_gowl_get_type ())
G_DECLARE_FINAL_TYPE(LaunchGowl, launch_gowl, LAUNCH, GOWL, GObject)

LaunchGowl *
launch_gowl_new(
	LaunchConfig  *config,
	LaunchLibrary *library,
	LaunchService *service
);

gchar *
launch_gowl_get_socket_path(
	LaunchConfig *config
);

gboolean
launch_gowl_is_available(
	LaunchConfig *config
);

gboolean
launch_gowl_get_connected(
	LaunchGowl *self
);

LaunchGowlRule *
launch_gowl_get_rule(
	LaunchGowl *self,
	LaunchItem *item
);

LaunchGowlRule *
launch_gowl_get_effective_rule(
	LaunchGowl *self,
	LaunchItem *item
);

gboolean
launch_gowl_set_rule(
	LaunchGowl            *self,
	LaunchItem            *item,
	const LaunchGowlRule  *rule,
	GError               **error
);

gboolean
launch_gowl_float_own_windows(
	LaunchConfig  *config,
	gint           width,
	gint           height,
	GError       **error
);

G_END_DECLS

#endif /* LAUNCH_GOWL_H */
