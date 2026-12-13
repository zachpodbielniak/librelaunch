/* launch-json.h - JSON views of the library model
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * One serialization of items, profiles, sessions and records, shared by
 * the control protocol, the CLI's JSON/YAML output and the MCP tools so
 * they never disagree about field names.
 */

#ifndef LAUNCH_JSON_H
#define LAUNCH_JSON_H

#if !defined(LAUNCH_INSIDE) && !defined(LAUNCH_COMPILATION)
#error "Only <librelaunch.h> can be included directly."
#endif

#include <json-glib/json-glib.h>
#include "core/launch-types.h"
#include "model/launch-records.h"

G_BEGIN_DECLS

JsonNode *
launch_item_to_json(
	LaunchItem *item
);

JsonNode *
launch_profile_to_json(
	LaunchProfile *profile
);

JsonNode *
launch_session_to_json(
	LaunchSession *session
);

JsonNode *
launch_session_record_to_json(
	const LaunchSessionRecord *record
);

JsonNode *
launch_note_to_json(
	const LaunchNote *note
);

JsonNode *
launch_link_to_json(
	const LaunchLink *link
);

JsonNode *
launch_metadata_entry_to_json(
	const LaunchMetadataEntry *entry
);

JsonNode *
launch_collection_to_json(
	LaunchCollection *collection
);

JsonNode *
launch_media_server_to_json(
	const LaunchMediaServer *server
);

JsonNode *
launch_stats_to_json(
	const LaunchStats *stats,
	LaunchLibrary     *library,
	guint              top
);

JsonNode *
launch_media_library_to_json(
	const LaunchMediaLibrary *library
);

JsonNode *
launch_media_entry_to_json(
	const LaunchMediaEntry *entry
);

G_END_DECLS

#endif /* LAUNCH_JSON_H */
