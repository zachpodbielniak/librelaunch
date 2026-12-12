/* launch-log.h - logging.level and logging.file
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#ifndef LAUNCH_LOG_H
#define LAUNCH_LOG_H

#if !defined(LAUNCH_INSIDE) && !defined(LAUNCH_COMPILATION)
#error "Only <librelaunch.h> can be included directly."
#endif

#include <glib.h>
#include "core/launch-types.h"

G_BEGIN_DECLS

void
launch_log_setup(
	LaunchConfig *config
);

GLogLevelFlags
launch_log_level_from_name(
	const gchar *name
);

G_END_DECLS

#endif /* LAUNCH_LOG_H */
