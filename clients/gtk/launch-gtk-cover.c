/* launch-gtk-cover.c - an item's cover art, or generated art
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Draws the item's cover (or, in hero mode, its hero) artwork cropped to
 * fill; without artwork it generates a cover: a diagonal gradient in two
 * colours derived from the title, a soft highlight, the item's icon and
 * its title.  Images are decoded at the size they are drawn, never at
 * full resolution.
 */

#include <math.h>
#include <string.h>
#include "launch-gtk-private.h"

struct _LaunchGtkCover
{
	GtkWidget      parent_instance;

	LaunchLibrary *library;
	LaunchItem    *item;
	gboolean       hero;
	gint           width;
	gint           height;
	GdkTexture    *texture;     /* decoded artwork, or NULL */
	gchar         *texture_key; /* path@size the texture was made from */
	gulong         notify_id;
	gulong         artwork_id;  /* the library's records-changed::artwork */
};

G_DEFINE_FINAL_TYPE(LaunchGtkCover, launch_gtk_cover, GTK_TYPE_WIDGET)

/* hue pairs for generated covers: saturated but not garish */
static const gchar *pairs[][2] = {
	{ "#6d5dfc", "#d13dd8" }, { "#0f9b8e", "#2463eb" }, { "#f2994a", "#eb5757" }, { "#11998e", "#38ef7d" },
	{ "#8e2de2", "#4a00e0" }, { "#ff512f", "#dd2476" }, { "#1fa2ff", "#12d8fa" }, { "#c94b4b", "#4b134f" },
	{ "#3a1c71", "#d76d77" }, { "#2c3e50", "#4ca1af" }, { "#e96443", "#904e95" }, { "#134e5e", "#71b280" },
	{ "#ff9966", "#ff5e62" }, { "#5433ff", "#20bdff" }, { "#16222a", "#3a6073" }, { "#7f00ff", "#e100ff" },
};

/* @r, @g, @b (0..1) made readable as an accent on dark and light themes:
 * saturated enough to read as a colour, bright enough to see */
static gchar *
readable_accent(
	gfloat r,
	gfloat g,
	gfloat b
){
	gfloat fh, fs, fv;
	gfloat fr, fg, fb;

	gtk_rgb_to_hsv(r, g, b, &fh, &fs, &fv);
	gtk_hsv_to_rgb(fh, MAX(fs, 0.45f), CLAMP(fv, 0.65f, 0.95f), &fr, &fg, &fb);
	return g_strdup_printf("#%02x%02x%02x", (guint)(fr * 255), (guint)(fg * 255), (guint)(fb * 255));
}

/*
 * The accent of a cover image: the average of its pixels, weighted
 * towards saturated ones (a grey background should not win over the
 * art), then lifted so it reads as an accent on dark and light themes.
 */
static gchar *
image_accent(
	const gchar *path
){
	g_autoptr(GdkPixbuf) pixbuf = gdk_pixbuf_new_from_file_at_scale(path, 32, 48, FALSE, NULL);
	const guchar *pixels;
	gdouble r, g, b, weight;
	gint x, y, stride, channels;

	if (pixbuf == NULL)
		return NULL;
	pixels = gdk_pixbuf_read_pixels(pixbuf);
	stride = gdk_pixbuf_get_rowstride(pixbuf);
	channels = gdk_pixbuf_get_n_channels(pixbuf);
	r = g = b = weight = 0;
	for (y = 0; y < gdk_pixbuf_get_height(pixbuf); y++)
	{
		for (x = 0; x < gdk_pixbuf_get_width(pixbuf); x++)
		{
			const guchar *p = pixels + y * stride + x * channels;
			gdouble pr = p[0] / 255.0, pg = p[1] / 255.0, pb = p[2] / 255.0;
			gdouble max = MAX(pr, MAX(pg, pb)), min = MIN(pr, MIN(pg, pb));
			gdouble w = 0.05 + (max > 0 ? (max - min) / max : 0) * max;

			r += pr * w;
			g += pg * w;
			b += pb * w;
			weight += w;
		}
	}
	if (weight <= 0)
		return NULL;
	return readable_accent((gfloat)(r / weight), (gfloat)(g / weight), (gfloat)(b / weight));
}

/**
 * launch_gtk_item_accent:
 * @library: the library
 * @item: an item
 *
 * The accent for @item: from its cover art when it has some (cached per
 * file), else the first colour of its generated art.
 *
 * Returns: (transfer full): "#rrggbb"
 */
gchar *
launch_gtk_item_accent(
	LaunchLibrary *library,
	LaunchItem    *item
){
	static GHashTable *cache = NULL;
	g_autoptr(LaunchArtwork) art = NULL;
	g_autofree gchar *top = NULL;
	g_autofree gchar *bottom = NULL;

	art = library != NULL ? launch_library_get_artwork(library, launch_item_get_id(item), LAUNCH_ARTWORK_COVER) : NULL;
	if (art != NULL && *art->path != '\0' && g_file_test(art->path, G_FILE_TEST_IS_REGULAR))
	{
		const gchar *cached;
		gchar *accent;

		if (cache == NULL)
			cache = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
		cached = g_hash_table_lookup(cache, art->path);
		if (cached != NULL)
			return g_strdup(cached);
		accent = image_accent(art->path);
		if (accent != NULL)
		{
			g_hash_table_replace(cache, g_strdup(art->path), g_strdup(accent));
			return accent;
		}
	}
	/* no art: the generated cover's colour, made readable too (its dark
	 * slates hid the selected sidebar row's label) */
	launch_gtk_item_colors(item, &top, &bottom);
	{
		GdkRGBA rgba;

		if (gdk_rgba_parse(&rgba, top))
			return readable_accent(rgba.red, rgba.green, rgba.blue);
	}
	return g_steal_pointer(&top);
}

/**
 * launch_gtk_item_colors:
 *
 * The generated-art colours of @item: stable for a title, so an item
 * keeps its look (and its dynamic accent) across sessions.
 */
void
launch_gtk_item_colors(
	LaunchItem *item,
	gchar     **top,
	gchar     **bottom
){
	guint index;

	index = g_str_hash(launch_item_get_title(item)) % G_N_ELEMENTS(pairs);
	*top = g_strdup(pairs[index][0]);
	*bottom = g_strdup(pairs[index][1]);
}

static void
launch_gtk_cover_dispose(
	GObject *object
){
	LaunchGtkCover *self;

	self = LAUNCH_GTK_COVER(object);
	if (self->item != NULL && self->notify_id != 0)
		g_signal_handler_disconnect(self->item, self->notify_id);
	self->notify_id = 0;
	g_clear_object(&self->item);
	if (self->library != NULL && self->artwork_id != 0)
		g_signal_handler_disconnect(self->library, self->artwork_id);
	self->artwork_id = 0;
	g_clear_object(&self->library);
	g_clear_object(&self->texture);
	g_clear_pointer(&self->texture_key, g_free);
	G_OBJECT_CLASS(launch_gtk_cover_parent_class)->dispose(object);
}

static void
launch_gtk_cover_measure(
	GtkWidget      *widget,
	GtkOrientation  orientation,
	gint            for_size,
	gint           *minimum,
	gint           *natural,
	gint           *minimum_baseline,
	gint           *natural_baseline
){
	LaunchGtkCover *self;

	(void)for_size;
	self = LAUNCH_GTK_COVER(widget);
	if (orientation == GTK_ORIENTATION_HORIZONTAL)
	{
		*minimum = self->hero ? 0 : self->width;
		*natural = self->width;
	}
	else
		*minimum = *natural = self->height;
	*minimum_baseline = *natural_baseline = -1;
}

/* decodes @path at most @w x @h (keeping its aspect) into a texture */
static GdkTexture *
load_scaled(
	const gchar *path,
	gint         w,
	gint         h
){
	g_autoptr(GdkPixbuf) pixbuf = NULL;
	g_autoptr(GBytes) bytes = NULL;

	pixbuf = gdk_pixbuf_new_from_file_at_scale(path, MAX(w, 1) * 2, MAX(h, 1) * 2, TRUE, NULL);
	if (pixbuf == NULL)
		return NULL;
	bytes = g_bytes_new(gdk_pixbuf_read_pixels(pixbuf),
	                    (gsize)gdk_pixbuf_get_rowstride(pixbuf) * (gsize)gdk_pixbuf_get_height(pixbuf));
	return gdk_memory_texture_new(gdk_pixbuf_get_width(pixbuf), gdk_pixbuf_get_height(pixbuf),
	                              gdk_pixbuf_get_has_alpha(pixbuf) ? GDK_MEMORY_R8G8B8A8 : GDK_MEMORY_R8G8B8, bytes,
	                              (gsize)gdk_pixbuf_get_rowstride(pixbuf));
}

/* the artwork texture for the current item and size, cached */
static GdkTexture *
artwork(
	LaunchGtkCover *self,
	gint            w,
	gint            h
){
	g_autoptr(LaunchArtwork) art = NULL;
	g_autofree gchar *key = NULL;

	if (self->item == NULL || self->library == NULL || launch_item_get_id(self->item) == NULL)
		return NULL;
	art = launch_library_get_artwork(self->library, launch_item_get_id(self->item),
	                                 self->hero ? LAUNCH_ARTWORK_HERO : LAUNCH_ARTWORK_COVER);
	if ((art == NULL || *art->path == '\0') && self->hero)
	{
		g_clear_pointer(&art, launch_artwork_free);
		art = launch_library_get_artwork(self->library, launch_item_get_id(self->item), LAUNCH_ARTWORK_COVER);
	}
	if (art == NULL || *art->path == '\0' || !g_file_test(art->path, G_FILE_TEST_IS_REGULAR))
		return NULL;
	key = g_strdup_printf("%s@%dx%d", art->path, w, h);
	if (g_strcmp0(key, self->texture_key) != 0)
	{
		g_clear_object(&self->texture);
		self->texture = load_scaled(art->path, w, h);
		g_free(self->texture_key);
		self->texture_key = g_steal_pointer(&key);
	}
	return self->texture;
}

/* draws @texture to fill @w x @h, centre-cropped */
static void
snapshot_fill(
	GtkSnapshot *snapshot,
	GdkTexture  *texture,
	gfloat       w,
	gfloat       h
){
	gfloat tw;
	gfloat th;
	gfloat scale;

	tw = gdk_texture_get_width(texture);
	th = gdk_texture_get_height(texture);
	scale = MAX(w / tw, h / th);
	gtk_snapshot_append_texture(snapshot, texture,
	                            &GRAPHENE_RECT_INIT((w - tw * scale) / 2, (h - th * scale) / 2, tw * scale,
	                                                th * scale));
}

/* the item's icon as a paintable, when it names one */
static GdkPaintable *
icon_paintable(
	LaunchGtkCover *self,
	gint            size
){
	g_autoptr(GIcon) gicon = NULL;
	const gchar *icon;
	GtkIconTheme *theme;

	if (self->item == NULL)
		return NULL;
	icon = launch_item_get_icon(self->item);
	if (icon == NULL || *icon == '\0')
		return NULL;
	gicon = g_icon_new_for_string(icon, NULL);
	if (gicon == NULL)
		return NULL;
	if (G_IS_FILE_ICON(gicon))
	{
		g_autofree gchar *path = g_file_get_path(g_file_icon_get_file(G_FILE_ICON(gicon)));
		GdkTexture *texture = path != NULL ? load_scaled(path, size, size) : NULL;

		return texture != NULL ? GDK_PAINTABLE(texture) : NULL;
	}
	theme = gtk_icon_theme_get_for_display(gtk_widget_get_display(GTK_WIDGET(self)));
	if (G_IS_THEMED_ICON(gicon) &&
	    !gtk_icon_theme_has_gicon(theme, gicon))
		return NULL;
	return GDK_PAINTABLE(gtk_icon_theme_lookup_by_gicon(theme, gicon, size, gtk_widget_get_scale_factor(GTK_WIDGET(self)),
	                                                    GTK_TEXT_DIR_NONE, GTK_ICON_LOOKUP_PRELOAD));
}

/* the generated cover: gradient, highlight, icon, title */
static void
snapshot_generated(
	LaunchGtkCover *self,
	GtkSnapshot    *snapshot,
	gfloat          w,
	gfloat          h
){
	g_autofree gchar *top = NULL;
	g_autofree gchar *bottom = NULL;
	g_autoptr(GdkPaintable) icon = NULL;
	g_autoptr(PangoLayout) layout = NULL;
	PangoFontDescription *font;
	GskColorStop stops[2];
	GskColorStop glow[2];
	GdkRGBA shadow;
	GdkRGBA white;
	gint text_w;
	gint text_h;
	gfloat icon_size;

	launch_gtk_item_colors(self->item, &top, &bottom);
	gdk_rgba_parse(&stops[0].color, top);
	gdk_rgba_parse(&stops[1].color, bottom);
	stops[0].offset = 0.0f;
	stops[1].offset = 1.0f;
	gtk_snapshot_append_linear_gradient(snapshot, &GRAPHENE_RECT_INIT(0, 0, w, h), &GRAPHENE_POINT_INIT(0, 0),
	                                    &GRAPHENE_POINT_INIT(w, h), stops, 2);

	/* a soft light from the upper left */
	glow[0].offset = 0.0f;
	glow[0].color = (GdkRGBA){ 1, 1, 1, 0.22f };
	glow[1].offset = 1.0f;
	glow[1].color = (GdkRGBA){ 1, 1, 1, 0.0f };
	gtk_snapshot_append_radial_gradient(snapshot, &GRAPHENE_RECT_INIT(0, 0, w, h), &GRAPHENE_POINT_INIT(w * 0.2f, h * 0.15f),
	                                    w * 0.9f, w * 0.9f, 0.0f, 1.0f, glow, 2);

	/* the icon, large, in the upper part */
	icon_size = MIN(w, h) * (self->hero ? 0.3f : 0.42f);
	icon = icon_paintable(self, (gint)icon_size);
	if (icon != NULL)
	{
		gtk_snapshot_save(snapshot);
		gtk_snapshot_translate(snapshot, &GRAPHENE_POINT_INIT((w - icon_size) / 2, h * 0.2f));
		gdk_paintable_snapshot(icon, snapshot, icon_size, icon_size);
		gtk_snapshot_restore(snapshot);
	}

	/* a darkening at the bottom for the title */
	{
		GskColorStop fade[2];

		fade[0].offset = 0.0f;
		fade[0].color = (GdkRGBA){ 0, 0, 0, 0.0f };
		fade[1].offset = 1.0f;
		fade[1].color = (GdkRGBA){ 0, 0, 0, 0.55f };
		gtk_snapshot_append_linear_gradient(snapshot, &GRAPHENE_RECT_INIT(0, h * 0.5f, w, h * 0.5f),
		                                    &GRAPHENE_POINT_INIT(0, h * 0.5f), &GRAPHENE_POINT_INIT(0, h), fade, 2);
	}

	/* the title, bold, wrapped, bottom-left; small covers get a monogram */
	if (self->hero)
		return;
	if (w < 90.0f)
	{
		g_autofree gchar *monogram = NULL;
		const gchar *title = launch_item_get_title(self->item);
		const gchar *second;

		if (icon != NULL)
			return;
		/* the first letters of the first two words */
		second = strchr(title, ' ');
		monogram = second != NULL && second[1] != '\0'
		           ? g_strdup_printf("%.*s%.*s", (gint)(g_utf8_next_char(title) - title), title,
		                             (gint)(g_utf8_next_char(second + 1) - (second + 1)), second + 1)
		           : g_utf8_substring(title, 0, 1);
		{
			gchar *upper = g_utf8_strup(monogram, -1);

			g_free(monogram);
			monogram = upper;
		}
		layout = gtk_widget_create_pango_layout(GTK_WIDGET(self), monogram);
		font = pango_font_description_new();
		pango_font_description_set_weight(font, PANGO_WEIGHT_HEAVY);
		pango_font_description_set_absolute_size(font, w * 0.42 * PANGO_SCALE);
		pango_layout_set_font_description(layout, font);
		pango_font_description_free(font);
		pango_layout_get_pixel_size(layout, &text_w, &text_h);
		white = (GdkRGBA){ 1, 1, 1, 0.95f };
		gtk_snapshot_save(snapshot);
		gtk_snapshot_translate(snapshot, &GRAPHENE_POINT_INIT((w - text_w) / 2, (h - text_h) / 2));
		gtk_snapshot_append_layout(snapshot, layout, &white);
		gtk_snapshot_restore(snapshot);
		return;
	}
	layout = gtk_widget_create_pango_layout(GTK_WIDGET(self), launch_item_get_title(self->item));
	font = pango_font_description_new();
	pango_font_description_set_weight(font, PANGO_WEIGHT_HEAVY);
	pango_font_description_set_absolute_size(font, MAX(w / 9.0, 9.0) * PANGO_SCALE);
	pango_layout_set_font_description(layout, font);
	pango_font_description_free(font);
	pango_layout_set_width(layout, (gint)((w - 24) * PANGO_SCALE));
	pango_layout_set_wrap(layout, PANGO_WRAP_WORD_CHAR);
	pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_END);
	pango_layout_set_height(layout, -3);
	pango_layout_get_pixel_size(layout, &text_w, &text_h);
	(void)text_w;
	shadow = (GdkRGBA){ 0, 0, 0, 0.45f };
	white = (GdkRGBA){ 1, 1, 1, 0.97f };
	gtk_snapshot_save(snapshot);
	gtk_snapshot_translate(snapshot, &GRAPHENE_POINT_INIT(13, h - text_h - 13));
	gtk_snapshot_append_layout(snapshot, layout, &shadow);
	gtk_snapshot_translate(snapshot, &GRAPHENE_POINT_INIT(-1, -1));
	gtk_snapshot_append_layout(snapshot, layout, &white);
	gtk_snapshot_restore(snapshot);
}

static void
launch_gtk_cover_snapshot(
	GtkWidget   *widget,
	GtkSnapshot *snapshot
){
	LaunchGtkCover *self;
	GskRoundedRect clip;
	GdkTexture *texture;
	gfloat w;
	gfloat h;
	gfloat radius;

	self = LAUNCH_GTK_COVER(widget);
	if (self->item == NULL)
		return;
	w = gtk_widget_get_width(widget);
	h = gtk_widget_get_height(widget);
	radius = self->hero ? 0.0f : 14.0f;
	gsk_rounded_rect_init_from_rect(&clip, &GRAPHENE_RECT_INIT(0, 0, w, h), radius);
	gtk_snapshot_push_rounded_clip(snapshot, &clip);

	texture = artwork(self, (gint)w, (gint)h);
	if (self->hero)
	{
		/* the hero: the art, blurred and darkened toward the bottom */
		gtk_snapshot_push_blur(snapshot, 36.0);
		if (texture != NULL)
			snapshot_fill(snapshot, texture, w, h);
		else
			snapshot_generated(self, snapshot, w, h);
		gtk_snapshot_pop(snapshot);
		{
			GskColorStop shade[2];

			shade[0].offset = 0.0f;
			shade[0].color = (GdkRGBA){ 0, 0, 0, 0.15f };
			shade[1].offset = 1.0f;
			shade[1].color = (GdkRGBA){ 0, 0, 0, 0.72f };
			gtk_snapshot_append_linear_gradient(snapshot, &GRAPHENE_RECT_INIT(0, 0, w, h), &GRAPHENE_POINT_INIT(0, 0),
			                                    &GRAPHENE_POINT_INIT(0, h), shade, 2);
		}
	}
	else if (texture != NULL)
		snapshot_fill(snapshot, texture, w, h);
	else
		snapshot_generated(self, snapshot, w, h);
	gtk_snapshot_pop(snapshot);
}

static void
launch_gtk_cover_class_init(
	LaunchGtkCoverClass *klass
){
	GObjectClass *object_class;
	GtkWidgetClass *widget_class;

	object_class = G_OBJECT_CLASS(klass);
	widget_class = GTK_WIDGET_CLASS(klass);
	object_class->dispose = launch_gtk_cover_dispose;
	widget_class->measure = launch_gtk_cover_measure;
	widget_class->snapshot = launch_gtk_cover_snapshot;
	gtk_widget_class_set_css_name(widget_class, "launch-cover");
}

static void
launch_gtk_cover_init(
	LaunchGtkCover *self
){
	self->width = 180;
	self->height = 270;
	gtk_widget_set_overflow(GTK_WIDGET(self), GTK_OVERFLOW_HIDDEN);
}

/* artwork of some item changed (a sync, a scan, another process): if it
 * is this cover's, decode it again and redraw */
static void
on_artwork_changed(
	LaunchLibrary *library,
	const gchar   *item_id,
	const gchar   *what,
	gpointer       user_data
){
	LaunchGtkCover *self = user_data;

	(void)library;
	(void)what;
	if (self->item == NULL || g_strcmp0(launch_item_get_id(self->item), item_id) != 0)
		return;
	g_clear_object(&self->texture);
	g_clear_pointer(&self->texture_key, g_free);
	gtk_widget_queue_draw(GTK_WIDGET(self));
}

GtkWidget *
launch_gtk_cover_new(
	LaunchLibrary *library,
	gboolean       hero
){
	LaunchGtkCover *self;

	self = g_object_new(LAUNCH_TYPE_GTK_COVER, NULL);
	self->library = library != NULL ? g_object_ref(library) : NULL;
	if (self->library != NULL)
		self->artwork_id = g_signal_connect(self->library, "records-changed::artwork", G_CALLBACK(on_artwork_changed),
		                                    self);
	self->hero = hero;
	if (hero)
		gtk_widget_add_css_class(GTK_WIDGET(self), "hero");
	return GTK_WIDGET(self);
}

/* redraw when the item's title or icon changes */
static void
on_item_notify(
	GObject    *item,
	GParamSpec *pspec,
	gpointer    user_data
){
	(void)item;
	(void)pspec;
	gtk_widget_queue_draw(GTK_WIDGET(user_data));
}

void
launch_gtk_cover_set_item(
	LaunchGtkCover *self,
	LaunchItem     *item
){
	g_return_if_fail(LAUNCH_IS_GTK_COVER(self));

	if (self->item == item)
		return;
	if (self->item != NULL && self->notify_id != 0)
		g_signal_handler_disconnect(self->item, self->notify_id);
	self->notify_id = 0;
	g_set_object(&self->item, item);
	g_clear_object(&self->texture);
	g_clear_pointer(&self->texture_key, g_free);
	if (item != NULL)
		self->notify_id = g_signal_connect(item, "notify", G_CALLBACK(on_item_notify), self);
	gtk_widget_queue_draw(GTK_WIDGET(self));
}

/*
 * Reports whether the current item has a readable artwork file of the
 * kind this cover draws, so callers can skip duplicating the title that
 * generated art already paints.
 */
gboolean
launch_gtk_cover_has_artwork(
	LaunchGtkCover *self
){
	g_autoptr(LaunchArtwork) art = NULL;

	g_return_val_if_fail(LAUNCH_IS_GTK_COVER(self), FALSE);
	if (self->item == NULL || self->library == NULL || launch_item_get_id(self->item) == NULL)
		return FALSE;
	art = launch_library_get_artwork(self->library, launch_item_get_id(self->item), LAUNCH_ARTWORK_COVER);
	return art != NULL && *art->path != '\0' && g_file_test(art->path, G_FILE_TEST_IS_REGULAR);
}

void
launch_gtk_cover_set_size(
	LaunchGtkCover *self,
	gint            width,
	gint            height
){
	g_return_if_fail(LAUNCH_IS_GTK_COVER(self));
	if (self->width == width && self->height == height)
		return;
	self->width = width;
	self->height = height;
	gtk_widget_queue_resize(GTK_WIDGET(self));
}
