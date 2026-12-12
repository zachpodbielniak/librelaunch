/* launch-query.h - LQL over the library: smart collections and `query`
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#ifndef LAUNCH_QUERY_H
#define LAUNCH_QUERY_H

#if !defined(LAUNCH_INSIDE) && !defined(LAUNCH_COMPILATION)
#error "Only <librelaunch.h> can be included directly."
#endif

#include <gio/gio.h>
#include "core/launch-types.h"

G_BEGIN_DECLS

#define LAUNCH_TYPE_QUERY_RESULT (launch_query_result_get_type ())
G_DECLARE_FINAL_TYPE(LaunchQueryResult, launch_query_result, LAUNCH, QUERY_RESULT, GObject)

LaunchQueryResult *
launch_query_run(
	LaunchLibrary  *library,
	const gchar    *text,
	GError        **error
);

GListModel *
launch_query_items(
	LaunchLibrary  *library,
	const gchar    *text,
	GError        **error
);

gchar **
launch_query_list_sources(
	void
);

guint
launch_query_result_get_n_columns(
	LaunchQueryResult *self
);

const gchar *
launch_query_result_get_column_name(
	LaunchQueryResult *self,
	guint              column
);

gint
launch_query_result_find_column(
	LaunchQueryResult *self,
	const gchar       *name
);

guint
launch_query_result_get_n_rows(
	LaunchQueryResult *self
);

gchar *
launch_query_result_get_text(
	LaunchQueryResult *self,
	guint              row,
	guint              column
);

gchar *
launch_query_result_to_text(
	LaunchQueryResult *self
);

gchar *
launch_query_result_to_csv(
	LaunchQueryResult *self
);

gchar *
launch_query_result_to_json(
	LaunchQueryResult *self
);

G_END_DECLS

#endif /* LAUNCH_QUERY_H */
