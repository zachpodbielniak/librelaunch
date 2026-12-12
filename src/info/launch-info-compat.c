/* launch-info-compat.c - ProtonDB ratings and Steam's device verdicts
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Two sources for Steam items, both without a key:
 *
 *   protondb       www.protondb.com/api/v1/reports/summaries/APPID.json:
 *                  {tier, bestReportedTier, trendingTier, confidence, score, total}
 *                  -> protondb_tier, protondb_trending, protondb_best,
 *                     protondb_confidence, protondb_score, protondb_reports
 *
 *   steam-compat   store.steampowered.com/saleaction/ajaxgetdeckappcompatibilityreport
 *                  ?nAppID=APPID: one verdict per device, each a
 *                  PREFIX_resolved_category (0 unknown, 1 unsupported,
 *                  2 playable, 3 verified) with PREFIX_resolved_items, the
 *                  checks behind it.  The bare resolved_category is the
 *                  Steam Deck; steamos_, machine_ (Steam Machine) and
 *                  frame_ (Steam Frame, standalone) follow.  Any other
 *                  PREFIX_resolved_category Valve adds is recorded the
 *                  same way, so a new device needs no code.
 *                  -> DEVICE_compat ("verified", ...), DEVICE_compat_notes
 */

#include <string.h>

#include "info/launch-http-private.h"

/* both only know Steam app ids */
static gboolean
is_steam_app(
	const LaunchInfoQuery *query
){
	return g_strcmp0(query->provider, LAUNCH_PROVIDER_STEAM) == 0 && query->provider_ref != NULL &&
	       *query->provider_ref != '\0' && strspn(query->provider_ref, "0123456789") == strlen(query->provider_ref);
}

/**
 * launch_compat_category_label:
 * @category: a Steam compatibility category
 *
 * Returns: "verified" (3), "playable" (2), "unsupported" (1) or "unknown"
 */
const gchar *
launch_compat_category_label(
	gint category
){
	switch (category)
	{
	case 3: return "verified";
	case 2: return "playable";
	case 1: return "unsupported";
	default: return "unknown";
	}
}

/**
 * launch_compat_device_name:
 * @device: a device key ("deck", "steamos", "machine", "frame", ...)
 *
 * Returns: (transfer full): how the device is shown ("Steam Deck", ...)
 */
gchar *
launch_compat_device_name(
	const gchar *device
){
	if (g_strcmp0(device, "deck") == 0)
		return g_strdup("Steam Deck");
	if (g_strcmp0(device, "steamos") == 0)
		return g_strdup("SteamOS");
	if (g_strcmp0(device, "machine") == 0)
		return g_strdup("Steam Machine");
	if (g_strcmp0(device, "frame") == 0)
		return g_strdup("Steam Frame");
	/* a device Valve adds later: its prefix, capitalised */
	{
		gchar *name = g_strdelimit(g_strdup(device), "_", ' ');

		if (*name != '\0')
			name[0] = g_ascii_toupper(name[0]);
		return name;
	}
}

/* "#SteamDeckVerified_TestResult_DefaultControllerConfigFullyFunctional"
 * -> "Default controller config fully functional" */
static gchar *
token_text(
	const gchar *token
){
	const gchar *start = token != NULL ? strstr(token, "TestResult_") : NULL;
	GString *out;
	const gchar *p;

	if (start == NULL)
		return g_strdup(token != NULL ? token : "");
	start += strlen("TestResult_");
	out = g_string_new(NULL);
	for (p = start; *p != '\0'; p++)
	{
		if (g_ascii_isupper(*p) && p != start && !g_ascii_isupper(p[-1]))
			g_string_append_c(out, ' ');
		g_string_append_c(out, out->len == 0 ? *p : g_ascii_tolower(*p));
	}
	return g_string_free(out, FALSE);
}

/* -- protondb ------------------------------------------------------------ */

#define LAUNCH_TYPE_INFO_PROTONDB (launch_info_protondb_get_type ())
G_DECLARE_FINAL_TYPE(LaunchInfoProtondb, launch_info_protondb, LAUNCH, INFO_PROTONDB, GObject)

struct _LaunchInfoProtondb
{
	GObject parent_instance;
};

static void launch_info_protondb_iface_init(LaunchInfoProviderInterface *iface);

G_DEFINE_FINAL_TYPE_WITH_CODE(LaunchInfoProtondb, launch_info_protondb, G_TYPE_OBJECT,
                              G_IMPLEMENT_INTERFACE(LAUNCH_TYPE_INFO_PROVIDER, launch_info_protondb_iface_init))

static const gchar *
protondb_get_id(
	LaunchInfoProvider *self
){
	(void)self;
	return "protondb";
}

static const gchar *
protondb_get_name(
	LaunchInfoProvider *self
){
	(void)self;
	return "ProtonDB";
}

static gboolean
protondb_handles(
	LaunchInfoProvider    *self,
	const LaunchInfoQuery *query
){
	(void)self;
	return is_steam_app(query);
}

static LaunchMetadataRecord *
protondb_fetch(
	LaunchInfoProvider     *self,
	const LaunchInfoQuery  *query,
	GObject                *session,
	GCancellable           *cancellable,
	GError                **error
){
	g_autoptr(LaunchMetadataRecord) record = NULL;
	g_autoptr(JsonNode) root = NULL;
	g_autoptr(GError) local = NULL;
	g_autofree gchar *path = g_strdup_printf("/api/v1/reports/summaries/%s.json", query->provider_ref);
	g_autofree gchar *url = launch_http_url("protondb", "https://www.protondb.com", path);
	g_autofree gchar *report_url = NULL;
	JsonObject *summary;

	(void)self;
	root = launch_http_get_json(SOUP_SESSION(session), url, NULL, cancellable, &local);
	if (root == NULL)
	{
		/* no reports for the game: nothing to say, not a failure */
		if (g_error_matches(local, LAUNCH_ERROR, LAUNCH_ERROR_NOT_FOUND))
			return NULL;
		g_propagate_error(error, g_steal_pointer(&local));
		return NULL;
	}
	if (!JSON_NODE_HOLDS_OBJECT(root))
		return NULL;
	summary = json_node_get_object(root);
	record = launch_metadata_record_new("protondb");
	launch_metadata_record_set_field(record, "protondb_tier", json_object_get_string_member_with_default(summary, "tier", NULL));
	launch_metadata_record_set_field(record, "protondb_trending",
	                                 json_object_get_string_member_with_default(summary, "trendingTier", NULL));
	launch_metadata_record_set_field(record, "protondb_best",
	                                 json_object_get_string_member_with_default(summary, "bestReportedTier", NULL));
	launch_metadata_record_set_field(record, "protondb_confidence",
	                                 json_object_get_string_member_with_default(summary, "confidence", NULL));
	if (json_object_has_member(summary, "score"))
	{
		gchar text[G_ASCII_DTOSTR_BUF_SIZE];

		g_ascii_formatd(text, sizeof(text), "%.2f", json_object_get_double_member(summary, "score"));
		launch_metadata_record_set_field(record, "protondb_score", text);
	}
	if (json_object_has_member(summary, "total"))
	{
		g_autofree gchar *text = g_strdup_printf("%" G_GINT64_FORMAT, json_object_get_int_member(summary, "total"));

		launch_metadata_record_set_field(record, "protondb_reports", text);
	}
	report_url = g_strdup_printf("https://www.protondb.com/app/%s", query->provider_ref);
	launch_metadata_record_add_link(record, "ProtonDB", report_url);
	return g_steal_pointer(&record);
}

static void
launch_info_protondb_iface_init(
	LaunchInfoProviderInterface *iface
){
	iface->get_id = protondb_get_id;
	iface->get_name = protondb_get_name;
	iface->handles = protondb_handles;
	iface->fetch = protondb_fetch;
}

static void
launch_info_protondb_class_init(
	LaunchInfoProtondbClass *klass
){
	(void)klass;
}

static void
launch_info_protondb_init(
	LaunchInfoProtondb *self
){
	(void)self;
}

LaunchInfoProvider *
launch_info_protondb_new(
	void
){
	return g_object_new(LAUNCH_TYPE_INFO_PROTONDB, NULL);
}

/* -- steam-compat ------------------------------------------------------------ */

#define LAUNCH_TYPE_INFO_STEAM_COMPAT (launch_info_steam_compat_get_type ())
G_DECLARE_FINAL_TYPE(LaunchInfoSteamCompat, launch_info_steam_compat, LAUNCH, INFO_STEAM_COMPAT, GObject)

struct _LaunchInfoSteamCompat
{
	GObject parent_instance;
};

static void launch_info_steam_compat_iface_init(LaunchInfoProviderInterface *iface);

G_DEFINE_FINAL_TYPE_WITH_CODE(LaunchInfoSteamCompat, launch_info_steam_compat, G_TYPE_OBJECT,
                              G_IMPLEMENT_INTERFACE(LAUNCH_TYPE_INFO_PROVIDER, launch_info_steam_compat_iface_init))

static const gchar *
steam_compat_get_id(
	LaunchInfoProvider *self
){
	(void)self;
	return "steam-compat";
}

static const gchar *
steam_compat_get_name(
	LaunchInfoProvider *self
){
	(void)self;
	return "Steam Deck, SteamOS, Machine and Frame compatibility";
}

static gboolean
steam_compat_handles(
	LaunchInfoProvider    *self,
	const LaunchInfoQuery *query
){
	(void)self;
	return is_steam_app(query);
}

/* the checks behind a verdict, one per line: "✓ Default controller config fully functional" */
static gchar *
verdict_notes(
	JsonNode *items
){
	GString *out = g_string_new(NULL);
	guint i;

	for (i = 0; items != NULL && JSON_NODE_HOLDS_ARRAY(items) && i < json_array_get_length(json_node_get_array(items));
	     i++)
	{
		JsonNode *item = json_array_get_element(json_node_get_array(items), i);
		g_autofree gchar *text = NULL;
		gint64 display;

		if (!JSON_NODE_HOLDS_OBJECT(item))
			continue;
		display = json_object_get_int_member_with_default(json_node_get_object(item), "display_type", 0);
		text = token_text(json_object_get_string_member_with_default(json_node_get_object(item), "loc_token", ""));
		/* 4 is a passed check; 3 a note; lower ones are problems */
		g_string_append_printf(out, "%s%s %s", out->len > 0 ? "\n" : "", display >= 4 ? "✓" : display == 3 ? "ⓘ" : "⚠",
		                       text);
	}
	return g_string_free(out, FALSE);
}

static LaunchMetadataRecord *
steam_compat_fetch(
	LaunchInfoProvider     *self,
	const LaunchInfoQuery  *query,
	GObject                *session,
	GCancellable           *cancellable,
	GError                **error
){
	g_autoptr(LaunchMetadataRecord) record = NULL;
	g_autoptr(JsonNode) root = NULL;
	g_autofree gchar *path = g_strdup_printf("/saleaction/ajaxgetdeckappcompatibilityreport?nAppID=%s&l=english",
	                                         query->provider_ref);
	g_autofree gchar *url = launch_http_url("steam-compat", "https://store.steampowered.com", path);
	g_autoptr(GList) members = NULL;
	JsonNode *results;
	GList *l;
	guint found = 0;

	(void)self;
	root = launch_http_get_json(SOUP_SESSION(session), url, NULL, cancellable, error);
	if (root == NULL)
		return NULL;
	results = launch_json_member(root, "results");
	if (results == NULL || !JSON_NODE_HOLDS_OBJECT(results))
		return NULL;     /* the store has no report for this app */
	record = launch_metadata_record_new("steam-compat");
	members = json_object_get_members(json_node_get_object(results));
	for (l = members; l != NULL; l = l->next)
	{
		const gchar *member = l->data;
		g_autofree gchar *device = NULL;
		g_autofree gchar *items_member = NULL;
		g_autofree gchar *key = NULL;
		g_autofree gchar *notes_key = NULL;
		g_autofree gchar *notes = NULL;
		JsonNode *value;

		if (!g_str_has_suffix(member, "resolved_category"))
			continue;
		value = json_object_get_member(json_node_get_object(results), member);
		if (value == NULL || !JSON_NODE_HOLDS_VALUE(value))
			continue;      /* null: Valve has not rated it for this device */
		/* "resolved_category" is the Deck; "frame_resolved_category" the Frame */
		device = strlen(member) == strlen("resolved_category")
		         ? g_strdup("deck") : g_strndup(member, strlen(member) - strlen("_resolved_category"));
		items_member = g_strdup_printf("%.*sresolved_items", (gint)(strlen(member) - strlen("resolved_category")),
		                               member);
		key = g_strdup_printf("%s_compat", device);
		notes_key = g_strdup_printf("%s_compat_notes", device);
		launch_metadata_record_set_field(record, key, launch_compat_category_label((gint)json_node_get_int(value)));
		notes = verdict_notes(json_object_get_member(json_node_get_object(results), items_member));
		if (*notes != '\0')
			launch_metadata_record_set_field(record, notes_key, notes);
		found++;
	}
	return found > 0 ? g_steal_pointer(&record) : NULL;
}

static void
launch_info_steam_compat_iface_init(
	LaunchInfoProviderInterface *iface
){
	iface->get_id = steam_compat_get_id;
	iface->get_name = steam_compat_get_name;
	iface->handles = steam_compat_handles;
	iface->fetch = steam_compat_fetch;
}

static void
launch_info_steam_compat_class_init(
	LaunchInfoSteamCompatClass *klass
){
	(void)klass;
}

static void
launch_info_steam_compat_init(
	LaunchInfoSteamCompat *self
){
	(void)self;
}

LaunchInfoProvider *
launch_info_steam_compat_new(
	void
){
	return g_object_new(LAUNCH_TYPE_INFO_STEAM_COMPAT, NULL);
}
