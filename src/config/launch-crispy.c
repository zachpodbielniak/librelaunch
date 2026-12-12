/* launch-crispy.c - compiling C files with crispy (library-private)
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * A config.c or crispy plugin is compiled once into a shared object in
 * $XDG_CACHE_HOME/librelaunch/crispy (keyed by the source, the flags and
 * the compiler version), then opened with GModule.  The objects resolve
 * the librelaunch API from the running binary, which is linked with
 * --export-dynamic.  This is trusted native code: nothing here sandboxes
 * it.
 */

#include <string.h>
#include "librelaunch.h"
#include "config/launch-crispy-private.h"
#include "launch-crispy-flags.h"
#include <crispy.h>

/*
 * extract_crispy_params:
 *
 * The value of an optional `#define CRISPY_PARAMS "..."` line: extra
 * compiler flags the file asks for.  Empty when there is none.
 */
static gchar *
extract_crispy_params(
	const gchar *source
){
	const gchar *pos;

	pos = source;
	while (pos != NULL && *pos != '\0')
	{
		const gchar *line_end;

		line_end = strchr(pos, '\n');
		if (line_end == NULL)
			line_end = pos + strlen(pos);
		if (g_str_has_prefix(pos, "#define CRISPY_PARAMS"))
		{
			const gchar *start;
			gchar *value;
			gsize len;

			start = pos + strlen("#define CRISPY_PARAMS");
			while (start < line_end && g_ascii_isspace(*start))
				start++;
			value = g_strndup(start, (gsize)(line_end - start));
			g_strstrip(value);
			len = strlen(value);
			if (len >= 2 && value[0] == '"' && value[len - 1] == '"')
			{
				gchar *unquoted;

				unquoted = g_strndup(value + 1, len - 2);
				g_free(value);
				value = unquoted;
			}
			return value;
		}
		pos = *line_end == '\n' ? line_end + 1 : NULL;
	}
	return g_strdup("");
}

/*
 * shell_expand:
 *
 * Expands CRISPY_PARAMS through /bin/sh (so `$(pkg-config ...)` works)
 * while keeping argument boundaries: the shell prints each word
 * NUL-terminated and each is re-quoted.  The file is the user's own
 * trusted code, so running its shell expansion is within that trust.
 */
static gchar *
shell_expand(
	const gchar  *params,
	GError      **error
){
	g_autofree gchar *script = NULL;
	g_autoptr(GSubprocess) process = NULL;
	g_autoptr(GBytes) output = NULL;
	g_autoptr(GBytes) diagnostics = NULL;
	GString *flags;
	const gchar *data;
	gsize length;
	gsize offset;

	if (params == NULL || *params == '\0')
		return g_strdup("");

	script = g_strdup_printf("printf '%%s\\0' %s", params);
	process = g_subprocess_new(G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_PIPE, error, "/bin/sh",
	                           "-c", script, NULL);
	if (process == NULL || !g_subprocess_communicate(process, NULL, NULL, &output, &diagnostics, error))
		return NULL;
	if (!g_subprocess_get_successful(process))
	{
		data = g_bytes_get_data(diagnostics, &length);
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_CONFIG, "CRISPY_PARAMS expansion failed: %.*s",
		            (gint)MIN(length, (gsize)G_MAXINT), data != NULL ? data : "");
		return NULL;
	}

	flags = g_string_new(NULL);
	data = g_bytes_get_data(output, &length);
	for (offset = 0; offset < length;)
	{
		g_autofree gchar *argument = NULL;
		g_autofree gchar *quoted = NULL;
		const gchar *end;
		gsize arg_len;

		end = memchr(data + offset, '\0', length - offset);
		arg_len = end != NULL ? (gsize)(end - data - offset) : length - offset;
		argument = g_strndup(data + offset, arg_len);
		quoted = g_shell_quote(argument);
		g_string_append_printf(flags, "%s ", quoted);
		offset += arg_len + 1;
	}
	return g_string_free(flags, FALSE);
}

/**
 * launch_crispy_include_flags: (skip)
 *
 * The flags that let a C file include <librelaunch.h>: the installed
 * headers when present, otherwise the source tree this library was built
 * from (a development build run in place), plus the include paths of
 * the libraries the public headers use beyond GLib (json-glib).
 * `$LAUNCH_CRISPY_CFLAGS` replaces all of it.
 *
 * Returns: (transfer full): compiler flags
 */
gchar *
launch_crispy_include_flags(
	void
){
	g_autofree gchar *installed = NULL;
	const gchar *env;

	env = g_getenv("LAUNCH_CRISPY_CFLAGS");
	if (env != NULL && *env != '\0')
		return g_strdup(env);

	installed = g_build_filename(LAUNCH_INCLUDEDIR, "librelaunch.h", NULL);
	if (g_file_test(installed, G_FILE_TEST_IS_REGULAR))
		return g_strdup_printf("-I%s %s", LAUNCH_INCLUDEDIR, LAUNCH_PUBLIC_DEP_CFLAGS);
	return g_strdup_printf("-I%s/src -I%s %s", LAUNCH_DEV_SRCDIR, LAUNCH_DEV_OUTDIR, LAUNCH_PUBLIC_DEP_CFLAGS);
}

/**
 * launch_crispy_compile: (skip)
 * @source_path: a C file
 * @force: recompile even when a cached object matches
 * @error: return location for a #GError
 *
 * Compiles @source_path into a cached shared object (crispy's GCC
 * backend, gnu89 like the rest of librelaunch) and returns its path.
 * Compiler diagnostics are part of @error's message.
 *
 * Returns: (transfer full) (nullable): the shared object's path
 */
gchar *
launch_crispy_compile(
	const gchar  *source_path,
	gboolean      force,
	GError      **error
){
	g_autoptr(CrispyGccCompiler) compiler = NULL;
	g_autoptr(CrispyFileCache) cache = NULL;
	g_autofree gchar *source = NULL;
	g_autofree gchar *raw_params = NULL;
	g_autofree gchar *params = NULL;
	g_autofree gchar *includes = NULL;
	g_autofree gchar *flags = NULL;
	g_autofree gchar *hash = NULL;
	g_autofree gchar *cache_dir = NULL;
	g_autoptr(GError) local = NULL;
	gchar *so_path;

	if (!g_file_get_contents(source_path, &source, NULL, &local))
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_IO, "%s", local->message);
		return NULL;
	}

	compiler = crispy_gcc_compiler_new(&local);
	if (compiler == NULL)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NOT_SUPPORTED, "no C compiler for %s: %s", source_path,
		            local->message);
		return NULL;
	}
	cache_dir = g_build_filename(g_get_user_cache_dir(), "librelaunch", "crispy", NULL);
	cache = crispy_file_cache_new_with_dir(cache_dir);

	/* the file's own CRISPY_PARAMS, then the librelaunch include path */
	raw_params = extract_crispy_params(source);
	params = shell_expand(raw_params, error);
	if (params == NULL)
		return NULL;
	includes = launch_crispy_include_flags();
	flags = g_strdup_printf("-std=gnu89 %s %s", includes, params);

	hash = crispy_cache_provider_compute_hash(CRISPY_CACHE_PROVIDER(cache), source, -1, flags,
	                                          crispy_compiler_get_version(CRISPY_COMPILER(compiler)));
	so_path = crispy_cache_provider_get_path(CRISPY_CACHE_PROVIDER(cache), hash);
	if (!force && crispy_cache_provider_has_valid(CRISPY_CACHE_PROVIDER(cache), hash, source_path))
		return so_path;

	if (!crispy_compiler_compile_shared(CRISPY_COMPILER(compiler), source_path, so_path, flags, &local))
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_CONFIG, "%s does not compile: %s", source_path,
		            local->message);
		g_free(so_path);
		return NULL;
	}
	return so_path;
}

/**
 * launch_crispy_open: (skip)
 * @so_path: a compiled shared object
 * @error: return location for a #GError
 *
 * Opens @so_path and makes it resident: code that may have registered
 * GTypes or callbacks is never unloaded.
 *
 * Returns: (transfer full) (nullable): the module
 */
GModule *
launch_crispy_open(
	const gchar  *so_path,
	GError      **error
){
	GModule *module;

	module = g_module_open(so_path, G_MODULE_BIND_LAZY | G_MODULE_BIND_LOCAL);
	if (module == NULL)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_CONFIG, "cannot open %s: %s", so_path, g_module_error());
		return NULL;
	}
	g_module_make_resident(module);
	return module;
}
