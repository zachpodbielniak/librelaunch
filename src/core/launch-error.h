/* launch-error.h - the librelaunch error domain
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#ifndef LAUNCH_ERROR_H
#define LAUNCH_ERROR_H

#if !defined(LAUNCH_INSIDE) && !defined(LAUNCH_COMPILATION)
#error "Only <librelaunch.h> can be included directly."
#endif

#include <glib-object.h>

G_BEGIN_DECLS

/**
 * LAUNCH_ERROR:
 *
 * The error domain of librelaunch.  Codes are #LaunchError.
 */
#define LAUNCH_ERROR (launch_error_quark ())

/**
 * LaunchError:
 * @LAUNCH_ERROR_FAILED: an unspecified failure
 * @LAUNCH_ERROR_CONFIG: a configuration value or file is invalid
 * @LAUNCH_ERROR_IO: reading or writing a file failed
 * @LAUNCH_ERROR_NOT_FOUND: the named item, profile, provider or method
 *   does not exist
 * @LAUNCH_ERROR_CONFLICT: the record changed since it was read (an
 *   optimistic-version mismatch) or a name is already taken
 * @LAUNCH_ERROR_INVALID: the request is malformed or a value is out of
 *   range
 * @LAUNCH_ERROR_NOT_SUPPORTED: the feature is not built in, or an
 *   implementation does not provide the requested operation
 * @LAUNCH_ERROR_PROVIDER: a provider could not scan, build or resolve
 * @LAUNCH_ERROR_LAUNCH: the process could not be started or tracked
 * @LAUNCH_ERROR_STORE: the library database failed
 * @LAUNCH_ERROR_PLUGIN: a plugin failed to load or run
 * @LAUNCH_ERROR_CONTROL: the control socket or its protocol failed
 * @LAUNCH_ERROR_NETWORK: a network request failed
 * @LAUNCH_ERROR_DENIED: a plugin hook or policy refused the operation
 * @LAUNCH_ERROR_NO_INSTANCE: no running librelaunch instance was found
 * @LAUNCH_ERROR_AUTH: a server refused the credentials (a wrong password,
 *   an expired or revoked token): sign in again
 *
 * Error codes in #LAUNCH_ERROR.  Append-only: values are never reordered,
 * renumbered or removed, because they cross the control socket.
 */
typedef enum
{
	LAUNCH_ERROR_FAILED,
	LAUNCH_ERROR_CONFIG,
	LAUNCH_ERROR_IO,
	LAUNCH_ERROR_NOT_FOUND,
	LAUNCH_ERROR_CONFLICT,
	LAUNCH_ERROR_INVALID,
	LAUNCH_ERROR_NOT_SUPPORTED,
	LAUNCH_ERROR_PROVIDER,
	LAUNCH_ERROR_LAUNCH,
	LAUNCH_ERROR_STORE,
	LAUNCH_ERROR_PLUGIN,
	LAUNCH_ERROR_CONTROL,
	LAUNCH_ERROR_NETWORK,
	LAUNCH_ERROR_DENIED,
	LAUNCH_ERROR_NO_INSTANCE,
	LAUNCH_ERROR_AUTH
} LaunchError;

GQuark
launch_error_quark(
	void
);

G_END_DECLS

#endif /* LAUNCH_ERROR_H */
