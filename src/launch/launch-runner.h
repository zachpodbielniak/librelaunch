/* launch-runner.h - Wine, Proton and umu-launcher runners
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#ifndef LAUNCH_RUNNER_H
#define LAUNCH_RUNNER_H

#if !defined(LAUNCH_INSIDE) && !defined(LAUNCH_COMPILATION)
#error "Only <librelaunch.h> can be included directly."
#endif

#include <gio/gio.h>
#include "core/launch-types.h"
#include "model/launch-item.h"
#include "launch/launch-command.h"

G_BEGIN_DECLS

/**
 * LaunchRunnerKind:
 * @LAUNCH_RUNNER_WINE: a Wine build (`wine`, `wine:NAME`)
 * @LAUNCH_RUNNER_PROTON: a Proton build run directly (`proton:NAME`)
 * @LAUNCH_RUNNER_UMU: umu-launcher (`umu`, `umu:PROTON`)
 *
 * Append-only.
 */
typedef enum
{
	LAUNCH_RUNNER_WINE,
	LAUNCH_RUNNER_PROTON,
	LAUNCH_RUNNER_UMU
} LaunchRunnerKind;

#define LAUNCH_TYPE_RUNNER_KIND (launch_runner_kind_get_type ())
GType
launch_runner_kind_get_type(
	void
) G_GNUC_CONST;

/**
 * LaunchRunner:
 * @id: what a profile's runner names it ("wine", "proton:GE-Proton9-20")
 * @kind: the kind
 * @name: a display name
 * @path: the program run (wine, the proton script, umu-run)
 *
 * One runner found on this machine.
 */
typedef struct
{
	gchar            *id;
	LaunchRunnerKind  kind;
	gchar            *name;
	gchar            *path;
} LaunchRunner;

#define LAUNCH_TYPE_RUNNER (launch_runner_get_type ())
GType
launch_runner_get_type(
	void
) G_GNUC_CONST;

LaunchRunner *
launch_runner_copy(
	const LaunchRunner *runner
);

void
launch_runner_free(
	LaunchRunner *runner
);

G_DEFINE_AUTOPTR_CLEANUP_FUNC(LaunchRunner, launch_runner_free)

GPtrArray *
launch_runner_list(
	LaunchConfig *config
);

LaunchRunner *
launch_runner_resolve(
	LaunchConfig  *config,
	const gchar   *spec,
	GError       **error
);

gchar *
launch_runner_get_prefix(
	LaunchConfig *config,
	LaunchItem   *item
);

gboolean
launch_runner_apply(
	LaunchConfig   *config,
	const gchar    *spec,
	LaunchItem     *item,
	LaunchCommand  *command,
	GError        **error
);

G_END_DECLS

#endif /* LAUNCH_RUNNER_H */
