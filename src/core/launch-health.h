/* launch-health.h - what is wrong in the library
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#ifndef LAUNCH_HEALTH_H
#define LAUNCH_HEALTH_H

#if !defined(LAUNCH_INSIDE) && !defined(LAUNCH_COMPILATION)
#error "Only <librelaunch.h> can be included directly."
#endif

#include "core/launch-types.h"

G_BEGIN_DECLS

/**
 * LaunchHealthKind:
 * @LAUNCH_HEALTH_CANNOT_LAUNCH: launching it would fail now (its program
 *   is gone, a wrapper is not installed, ...)
 * @LAUNCH_HEALTH_NO_COVER: a game or ROM with no cover art (or one whose
 *   file is gone)
 * @LAUNCH_HEALTH_DUPLICATE: another item has the same title
 *
 * What a #LaunchHealthIssue is about.  Nicks: "cannot-launch",
 * "no-cover", "duplicate".
 */
typedef enum
{
	LAUNCH_HEALTH_CANNOT_LAUNCH,
	LAUNCH_HEALTH_NO_COVER,
	LAUNCH_HEALTH_DUPLICATE
} LaunchHealthKind;

#define LAUNCH_TYPE_HEALTH_KIND (launch_health_kind_get_type ())
GType
launch_health_kind_get_type(
	void
) G_GNUC_CONST;

/**
 * LaunchHealthIssue:
 * @item_id: the item it is about
 * @kind: what is wrong
 * @message: a sentence saying what (the launch error, say)
 * @other_id: (nullable): for a duplicate, the item it duplicates
 *
 * One problem with one item.
 */
typedef struct
{
	gchar            *item_id;
	LaunchHealthKind  kind;
	gchar            *message;
	gchar            *other_id;
} LaunchHealthIssue;

#define LAUNCH_TYPE_HEALTH_ISSUE (launch_health_issue_get_type ())
GType
launch_health_issue_get_type(
	void
) G_GNUC_CONST;

LaunchHealthIssue *
launch_health_issue_new(
	const gchar      *item_id,
	LaunchHealthKind  kind,
	const gchar      *message,
	const gchar      *other_id
);

LaunchHealthIssue *
launch_health_issue_copy(
	const LaunchHealthIssue *issue
);

void
launch_health_issue_free(
	LaunchHealthIssue *issue
);

G_DEFINE_AUTOPTR_CLEANUP_FUNC(LaunchHealthIssue, launch_health_issue_free)

GPtrArray *
launch_service_check_health(
	LaunchService *self
);

G_END_DECLS

#endif /* LAUNCH_HEALTH_H */
