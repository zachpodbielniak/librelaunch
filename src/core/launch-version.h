/* launch-version.h - version information for librelaunch
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The numbers come from config.mk through the generated
 * launch-version-generated.h; config.mk is the single source of truth.
 */

#ifndef LAUNCH_VERSION_H
#define LAUNCH_VERSION_H

#if !defined(LAUNCH_INSIDE) && !defined(LAUNCH_COMPILATION)
#error "Only <librelaunch.h> can be included directly."
#endif

#include <glib.h>
#include "launch-version-generated.h"

G_BEGIN_DECLS

/**
 * LAUNCH_CHECK_VERSION:
 * @major: required major version
 * @minor: required minor version
 * @micro: required micro version
 *
 * Compile-time check that the librelaunch headers are at least the given
 * version.
 */
#define LAUNCH_CHECK_VERSION(major, minor, micro) \
	(LAUNCH_MAJOR_VERSION > (major) || \
	 (LAUNCH_MAJOR_VERSION == (major) && LAUNCH_MINOR_VERSION > (minor)) || \
	 (LAUNCH_MAJOR_VERSION == (major) && LAUNCH_MINOR_VERSION == (minor) && \
	  LAUNCH_MICRO_VERSION >= (micro)))

guint
launch_get_major_version(
	void
);

guint
launch_get_minor_version(
	void
);

guint
launch_get_micro_version(
	void
);

const gchar *
launch_get_version_string(
	void
);

const gchar *
launch_get_git_sha(
	void
);

gchar *
launch_get_features_string(
	void
);

G_END_DECLS

#endif /* LAUNCH_VERSION_H */
