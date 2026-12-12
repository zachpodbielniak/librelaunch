/* launch-types.h - forward declarations for librelaunch
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Forward typedefs so headers can name each other's types without
 * include cycles.  The G_DECLARE_* macros repeat the same typedef, which
 * GCC accepts.
 */

#ifndef LAUNCH_TYPES_H
#define LAUNCH_TYPES_H

#if !defined(LAUNCH_INSIDE) && !defined(LAUNCH_COMPILATION)
#error "Only <librelaunch.h> can be included directly."
#endif

#include <glib-object.h>

G_BEGIN_DECLS

typedef struct _LaunchApp              LaunchApp;
typedef struct _LaunchFrontend         LaunchFrontend;
typedef struct _LaunchFrontendRegistry LaunchFrontendRegistry;
typedef struct _LaunchConfig           LaunchConfig;
typedef struct _LaunchItem             LaunchItem;
typedef struct _LaunchProfile          LaunchProfile;
typedef struct _LaunchCollection       LaunchCollection;
typedef struct _LaunchLibrary          LaunchLibrary;
typedef struct _LaunchService          LaunchService;
typedef struct _LaunchSession          LaunchSession;
typedef struct _LaunchProvider         LaunchProvider;
typedef struct _LaunchControlServer    LaunchControlServer;
typedef struct _LaunchPluginManager    LaunchPluginManager;
typedef struct _LaunchSaves            LaunchSaves;
typedef struct _LaunchGowl             LaunchGowl;
typedef struct _LaunchMediaManager     LaunchMediaManager;

G_END_DECLS

#endif /* LAUNCH_TYPES_H */
