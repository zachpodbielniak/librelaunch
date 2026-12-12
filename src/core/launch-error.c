/* launch-error.c - the librelaunch error domain
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#include "librelaunch.h"

/**
 * launch_error_quark:
 *
 * Returns: the #GQuark of the #LAUNCH_ERROR domain
 */
G_DEFINE_QUARK(launch-error-quark, launch_error)
