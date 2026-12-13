/* librelaunch.h - umbrella header for librelaunch-1.0
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The only header consumers include.  Every other public header refuses
 * direct inclusion unless LAUNCH_INSIDE (set here) or LAUNCH_COMPILATION
 * (set by the library build) is defined.
 */

#ifndef LIBRELAUNCH_H
#define LIBRELAUNCH_H

#define LAUNCH_INSIDE

#include "core/launch-types.h"
#include "core/launch-version.h"
#include "core/launch-error.h"
#include "core/launch-enums.h"
#include "config/launch-config-schema.h"
#include "config/launch-config.h"
#include "model/launch-item.h"
#include "model/launch-profile.h"
#include "model/launch-records.h"
#include "launch/launch-command.h"
#include "interfaces/launch-importer.h"
#include "media/launch-media-types.h"
#include "store/launch-library.h"
#include "launch/launch-session.h"
#include "provider/launch-provider.h"
#include "provider/launch-provider-registry.h"
#include "provider/launch-vdf.h"
#include "launch/launch-process.h"
#include "launch/launch-runner.h"
#include "provider/launch-builtin-providers.h"
#include "info/launch-secrets.h"
#include "info/launch-art-cache.h"
#include "info/launch-info-provider.h"
#include "info/launch-metadata.h"
#include "info/launch-compat.h"
#include "core/launch-service.h"
#include "core/launch-health.h"
#include "lql/launch-query.h"
#include "keys/launch-keymap.h"
#include "keys/launch-commands.h"
#include "theme/launch-theme.h"
#include "plugin/launch-plugin.h"
#include "plugin/launch-plugin-runtime.h"
#include "plugin/launch-plugin-manager.h"
#include "control/launch-json.h"
#include "control/launch-control-server.h"
#include "control/launch-control-client.h"
#include "control/launch-control-provider.h"
#include "core/launch-log.h"
#include "core/launch-desktop-entry.h"
#include "input/launch-gamepad.h"
#include "saves/launch-saves.h"
#include "gowl/launch-gowl.h"
#include "media/launch-media-backend.h"
#include "media/launch-media-manager.h"
#include "core/launch-app.h"
#include "frontend/launch-frontend.h"
#include "frontend/launch-frontend-registry.h"

#undef LAUNCH_INSIDE

#endif /* LIBRELAUNCH_H */
