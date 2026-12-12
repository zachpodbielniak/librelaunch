/* launch-info-appstream.c - AppStream metainfo of installed applications
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Applications ship ID.metainfo.xml (or ID.appdata.xml) in
 * share/metainfo; flatpaks export theirs.  This source reads the file of
 * a system or flatpak item locally (no network): name, summary,
 * description, developer, license, homepage and the first screenshot.
 */

#include <string.h>

#include "info/launch-http-private.h"

/* -- parsing ---------------------------------------------------------------- */

typedef struct
{
	GString  *text;            /* character data of the current element */
	gint      lang_depth;      /* >0 inside an element with xml:lang */
	gint      description;     /* >0 inside <description> */
	gint      developer;       /* >0 inside <developer> */
	gint      screenshot;      /* >0 inside the default <screenshot> */
	gboolean  url_homepage;
	gboolean  image_source;
	gchar    *name;
	gchar    *summary;
	GString  *paragraphs;
	gchar    *developer_name;
	gchar    *license;
	gchar    *homepage;
	gchar    *screenshot_url;
	gchar    *id;
	gint      depth;
} Parse;

static gboolean
has_lang(
	const gchar **names
){
	guint i;

	for (i = 0; names[i] != NULL; i++)
	{
		if (g_strcmp0(names[i], "xml:lang") == 0)
			return TRUE;
	}
	return FALSE;
}

static const gchar *
attribute(
	const gchar **names,
	const gchar **values,
	const gchar  *wanted
){
	guint i;

	for (i = 0; names[i] != NULL; i++)
	{
		if (g_strcmp0(names[i], wanted) == 0)
			return values[i];
	}
	return NULL;
}

static void
on_start(
	GMarkupParseContext  *context,
	const gchar          *element,
	const gchar         **names,
	const gchar         **values,
	gpointer              user_data,
	GError              **error
){
	Parse *p = user_data;

	(void)context;
	(void)error;
	p->depth++;
	if (p->lang_depth > 0 || has_lang(names))
		p->lang_depth++;
	g_string_truncate(p->text, 0);
	if (g_strcmp0(element, "description") == 0)
		p->description++;
	else if (g_strcmp0(element, "developer") == 0)
		p->developer++;
	else if (g_strcmp0(element, "screenshot") == 0 && p->screenshot_url == NULL &&
	         (g_strcmp0(attribute(names, values, "type"), "default") == 0 || p->screenshot == 0))
		p->screenshot++;
	else if (g_strcmp0(element, "url") == 0)
		p->url_homepage = g_strcmp0(attribute(names, values, "type"), "homepage") == 0;
	else if (g_strcmp0(element, "image") == 0)
		p->image_source = attribute(names, values, "type") == NULL ||
		                  g_strcmp0(attribute(names, values, "type"), "source") == 0;
}

static void
on_end(
	GMarkupParseContext  *context,
	const gchar          *element,
	gpointer              user_data,
	GError              **error
){
	Parse *p = user_data;
	g_autofree gchar *text = g_strstrip(g_strdup(p->text->str));
	gboolean localized = p->lang_depth > 0;

	(void)context;
	(void)error;
	/* only the untranslated texts; a <component> is depth 1 */
	if (!localized && *text != '\0')
	{
		if (p->description > 0 && (g_strcmp0(element, "p") == 0 || g_strcmp0(element, "li") == 0))
			g_string_append_printf(p->paragraphs, "%s%s%s", p->paragraphs->len > 0 ? "\n\n" : "",
			                       g_strcmp0(element, "li") == 0 ? "- " : "", text);
		else if (g_strcmp0(element, "name") == 0 && p->depth == 2 && p->name == NULL)
			p->name = g_strdup(text);
		else if (g_strcmp0(element, "name") == 0 && p->developer > 0 && p->developer_name == NULL)
			p->developer_name = g_strdup(text);
		else if (g_strcmp0(element, "developer_name") == 0 && p->developer_name == NULL)
			p->developer_name = g_strdup(text);
		else if (g_strcmp0(element, "summary") == 0 && p->depth == 2 && p->summary == NULL)
			p->summary = g_strdup(text);
		else if (g_strcmp0(element, "project_license") == 0 && p->license == NULL)
			p->license = g_strdup(text);
		else if (g_strcmp0(element, "url") == 0 && p->url_homepage && p->homepage == NULL)
			p->homepage = g_strdup(text);
		else if (g_strcmp0(element, "image") == 0 && p->screenshot > 0 && p->image_source && p->screenshot_url == NULL)
			p->screenshot_url = g_strdup(text);
		else if (g_strcmp0(element, "id") == 0 && p->depth == 2 && p->id == NULL)
			p->id = g_strdup(text);
	}
	if (g_strcmp0(element, "description") == 0)
		p->description--;
	else if (g_strcmp0(element, "developer") == 0)
		p->developer--;
	else if (g_strcmp0(element, "screenshot") == 0 && p->screenshot > 0)
		p->screenshot--;
	if (p->lang_depth > 0)
		p->lang_depth--;
	p->depth--;
	g_string_truncate(p->text, 0);
}

static void
on_text(
	GMarkupParseContext  *context,
	const gchar          *text,
	gsize                 length,
	gpointer              user_data,
	GError              **error
){
	Parse *p = user_data;

	(void)context;
	(void)error;
	g_string_append_len(p->text, text, (gssize)length);
}

/* -- finding the file ------------------------------------------------------------ */

/* the AppStream id of a system or flatpak item */
static gchar *
appstream_id(
	const LaunchInfoQuery *query
){
	const gchar *ref = query->provider_ref;
	const gchar *colon;

	if (ref == NULL)
		return NULL;
	if (g_strcmp0(query->provider, LAUNCH_PROVIDER_FLATPAK) == 0)
	{
		colon = strchr(ref, ':');
		return g_strdup(colon != NULL ? colon + 1 : ref);
	}
	if (g_strcmp0(query->provider, LAUNCH_PROVIDER_SYSTEM) == 0 && g_str_has_suffix(ref, ".desktop"))
		return g_strndup(ref, strlen(ref) - strlen(".desktop"));
	return NULL;
}

/* share/ directories that may hold metainfo, most specific first */
static GPtrArray *
share_dirs(
	const gchar *id
){
	GPtrArray *dirs = g_ptr_array_new_with_free_func(g_free);
	const gchar * const *system = g_get_system_data_dirs();
	guint i;

	g_ptr_array_add(dirs, g_build_filename(g_get_user_data_dir(), "flatpak", "app", id, "current", "active", "files",
	                                       "share", NULL));
	g_ptr_array_add(dirs, g_build_filename("/var/lib/flatpak/app", id, "current", "active", "files", "share", NULL));
	g_ptr_array_add(dirs, g_strdup(g_get_user_data_dir()));
	g_ptr_array_add(dirs, g_build_filename(g_get_user_data_dir(), "flatpak", "exports", "share", NULL));
	g_ptr_array_add(dirs, g_strdup("/var/lib/flatpak/exports/share"));
	for (i = 0; system[i] != NULL; i++)
		g_ptr_array_add(dirs, g_strdup(system[i]));
	return dirs;
}

static gchar *
find_metainfo(
	const gchar *id
){
	static const gchar *suffixes[] = { ".metainfo.xml", ".appdata.xml", ".desktop.metainfo.xml",
	                                   ".desktop.appdata.xml", NULL };
	g_autoptr(GPtrArray) dirs = share_dirs(id);
	guint i;
	guint j;

	for (i = 0; i < dirs->len; i++)
	{
		for (j = 0; suffixes[j] != NULL; j++)
		{
			g_autofree gchar *file = g_strconcat(id, suffixes[j], NULL);
			g_autofree gchar *path = g_build_filename(g_ptr_array_index(dirs, i), "metainfo", file, NULL);

			if (g_file_test(path, G_FILE_TEST_IS_REGULAR))
				return g_steal_pointer(&path);
		}
	}
	return NULL;
}

/* -- the source -------------------------------------------------------------------- */

#define LAUNCH_TYPE_INFO_APPSTREAM (launch_info_appstream_get_type ())
G_DECLARE_FINAL_TYPE(LaunchInfoAppstream, launch_info_appstream, LAUNCH, INFO_APPSTREAM, GObject)

struct _LaunchInfoAppstream
{
	GObject parent_instance;
};

static void launch_info_appstream_iface_init(LaunchInfoProviderInterface *iface);

G_DEFINE_FINAL_TYPE_WITH_CODE(LaunchInfoAppstream, launch_info_appstream, G_TYPE_OBJECT,
                              G_IMPLEMENT_INTERFACE(LAUNCH_TYPE_INFO_PROVIDER, launch_info_appstream_iface_init))

static const gchar *
appstream_get_id(
	LaunchInfoProvider *self
){
	(void)self;
	return "appstream";
}

static const gchar *
appstream_get_name(
	LaunchInfoProvider *self
){
	(void)self;
	return "AppStream";
}

static gboolean
appstream_handles(
	LaunchInfoProvider    *self,
	const LaunchInfoQuery *query
){
	g_autofree gchar *id = appstream_id(query);

	(void)self;
	return id != NULL;
}

static LaunchMetadataRecord *
appstream_fetch(
	LaunchInfoProvider     *self,
	const LaunchInfoQuery  *query,
	GObject                *session,
	GCancellable           *cancellable,
	GError                **error
){
	static const GMarkupParser parser = { on_start, on_end, on_text, NULL, NULL };
	g_autoptr(GMarkupParseContext) context = NULL;
	g_autoptr(LaunchMetadataRecord) record = NULL;
	g_autoptr(GError) local = NULL;
	g_autofree gchar *id = appstream_id(query);
	g_autofree gchar *path = NULL;
	g_autofree gchar *text = NULL;
	gsize length;
	Parse p;

	(void)self;
	(void)session;
	(void)cancellable;
	path = id != NULL ? find_metainfo(id) : NULL;
	if (path == NULL || !g_file_get_contents(path, &text, &length, NULL))
		return NULL;
	memset(&p, 0, sizeof(p));
	p.text = g_string_new(NULL);
	p.paragraphs = g_string_new(NULL);
	context = g_markup_parse_context_new(&parser, G_MARKUP_DEFAULT_FLAGS, &p, NULL);
	if (!g_markup_parse_context_parse(context, text, (gssize)length, &local) ||
	    !g_markup_parse_context_end_parse(context, &local))
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_INVALID, "%s: %s", path, local->message);
	else
	{
		record = launch_metadata_record_new("appstream");
		record->title = g_strdup(p.name);
		record->description = p.paragraphs->len > 0 ? g_strdup(p.paragraphs->str) : g_strdup(p.summary);
		launch_metadata_record_set_field(record, "summary", p.summary);
		launch_metadata_record_set_field(record, "developer", p.developer_name);
		launch_metadata_record_set_field(record, "license", p.license);
		launch_metadata_record_add_link(record, "Homepage", p.homepage);
		launch_metadata_record_add_screenshot(record, p.screenshot_url);
	}
	g_string_free(p.text, TRUE);
	g_string_free(p.paragraphs, TRUE);
	g_free(p.name);
	g_free(p.summary);
	g_free(p.developer_name);
	g_free(p.license);
	g_free(p.homepage);
	g_free(p.screenshot_url);
	g_free(p.id);
	return record != NULL && !launch_metadata_record_is_empty(record) ? g_steal_pointer(&record) : NULL;
}

static void
launch_info_appstream_iface_init(
	LaunchInfoProviderInterface *iface
){
	iface->get_id = appstream_get_id;
	iface->get_name = appstream_get_name;
	iface->handles = appstream_handles;
	iface->fetch = appstream_fetch;
}

static void
launch_info_appstream_class_init(
	LaunchInfoAppstreamClass *klass
){
	(void)klass;
}

static void
launch_info_appstream_init(
	LaunchInfoAppstream *self
){
	(void)self;
}

LaunchInfoProvider *
launch_info_appstream_new(
	void
){
	return g_object_new(LAUNCH_TYPE_INFO_APPSTREAM, NULL);
}
