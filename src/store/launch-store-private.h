/* launch-store-private.h - the SQLite database (library-private)
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Thin layer over orm-glib: open with migrations, run statements with
 * bound parameters, nest transactions.  Only LaunchLibrary uses it; every
 * other part of librelaunch goes through the library's API.  orm-glib is
 * a private dependency, so this header is never installed.
 */

#ifndef LAUNCH_STORE_PRIVATE_H
#define LAUNCH_STORE_PRIVATE_H

#include <glib-object.h>
#include <orm.h>

G_BEGIN_DECLS

#define LAUNCH_TYPE_STORE (launch_store_get_type ())
G_DECLARE_FINAL_TYPE(LaunchStore, launch_store, LAUNCH, STORE, GObject)

/* the newest schema migration this build knows */
#define LAUNCH_STORE_SCHEMA_VERSION (3)

LaunchStore *
launch_store_open(
	const gchar  *path,
	GError      **error
);

const gchar *
launch_store_get_path(
	LaunchStore *self
);

gint64
launch_store_get_schema_version(
	LaunchStore *self
);

gboolean
launch_store_exec(
	LaunchStore  *self,
	GError      **error,
	const gchar  *sql,
	...
) G_GNUC_NULL_TERMINATED;

OrmResult *
launch_store_query(
	LaunchStore  *self,
	GError      **error,
	const gchar  *sql,
	...
) G_GNUC_NULL_TERMINATED;

gint
launch_store_changes(
	LaunchStore *self
);

gint64
launch_store_last_insert_rowid(
	LaunchStore *self
);

gint64
launch_store_data_version(
	LaunchStore *self
);

gboolean
launch_store_begin(
	LaunchStore  *self,
	GError      **error
);

gboolean
launch_store_commit(
	LaunchStore  *self,
	GError      **error
);

void
launch_store_rollback(
	LaunchStore *self
);

/* OrmValue constructors for the varargs, which take ownership */
#define LS_STR(s)  orm_value_new_string((s) != NULL ? (s) : "")
#define LS_INT(i)  orm_value_new_integer((gint64)(i))

G_END_DECLS

#endif /* LAUNCH_STORE_PRIVATE_H */
