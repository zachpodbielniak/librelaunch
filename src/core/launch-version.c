/* launch-version.c - version information for librelaunch
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#include "librelaunch.h"

/**
 * launch_get_major_version:
 *
 * Returns: the major version of the running library
 */
guint
launch_get_major_version(
	void
){
	return LAUNCH_MAJOR_VERSION;
}

/**
 * launch_get_minor_version:
 *
 * Returns: the minor version of the running library
 */
guint
launch_get_minor_version(
	void
){
	return LAUNCH_MINOR_VERSION;
}

/**
 * launch_get_micro_version:
 *
 * Returns: the micro version of the running library
 */
guint
launch_get_micro_version(
	void
){
	return LAUNCH_MICRO_VERSION;
}

/**
 * launch_get_version_string:
 *
 * Returns: (transfer none): the version as "MAJOR.MINOR.MICRO"
 */
const gchar *
launch_get_version_string(
	void
){
	return LAUNCH_VERSION_STRING;
}

/**
 * launch_get_git_sha:
 *
 * Returns: (transfer none): the short git commit the library was built
 *   from ("unknown" outside a checkout, "-dirty" appended for local edits)
 */
const gchar *
launch_get_git_sha(
	void
){
	return LAUNCH_GIT_SHA;
}

/**
 * launch_get_features_string:
 *
 * Lists the optional features compiled into the library, for `--version`
 * and bug reports.  Each feature is "+name" when built and "-name" when
 * not, so the absence of a feature is visible too.
 *
 * Returns: (transfer full): a space-separated feature list
 */
gchar *
launch_get_features_string(
	void
){
	GString *features;

	features = g_string_new(NULL);

	/* one entry per optional switch in config.mk, in its order */
#ifdef LAUNCH_HAVE_LUA
	g_string_append(features, "+lua");
#else
	g_string_append(features, "-lua");
#endif
#ifdef LAUNCH_HAVE_SUET
	g_string_append(features, " +tallow");
#else
	g_string_append(features, " -tallow");
#endif
	/* crispy is always vendored: config.c and crispy plugins */
	g_string_append(features, " +crispy");
#ifdef LAUNCH_HAVE_FLATPAK
	g_string_append(features, " +libflatpak");
#else
	g_string_append(features, " -libflatpak");
#endif
#ifdef LAUNCH_HAVE_SECRET
	g_string_append(features, " +libsecret");
#else
	g_string_append(features, " -libsecret");
#endif

	return g_string_free(features, FALSE);
}
