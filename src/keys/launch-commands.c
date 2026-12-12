/* launch-commands.c - named commands and the minibuffer
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#include <string.h>
#include "librelaunch.h"

/* -- LaunchCommands ---------------------------------------------------------- */

typedef struct
{
	gchar             *description;
	LaunchCommandFunc  func;
	gpointer           user_data;
	GDestroyNotify     destroy;
} CommandEntry;

static void
command_entry_free(
	gpointer data
){
	CommandEntry *entry;

	entry = data;
	if (entry->destroy != NULL)
		entry->destroy(entry->user_data);
	g_free(entry->description);
	g_free(entry);
}

/**
 * LaunchCommands:
 *
 * A registry of named commands ("launch-item", "toggle-view").  Key
 * bindings, M-x, menus, the control socket and plugins all name commands;
 * a frontend registers the implementations it owns (selection, views),
 * the library's operations are reached through them.
 */
struct _LaunchCommands
{
	GObject     parent_instance;

	GHashTable *commands;  /* name -> CommandEntry */
};

G_DEFINE_FINAL_TYPE(LaunchCommands, launch_commands, G_TYPE_OBJECT)

enum
{
	CMD_SIGNAL_RAN,
	CMD_N_SIGNALS
};

static guint command_signals[CMD_N_SIGNALS];

static void
launch_commands_finalize(
	GObject *object
){
	g_hash_table_unref(LAUNCH_COMMANDS(object)->commands);
	G_OBJECT_CLASS(launch_commands_parent_class)->finalize(object);
}

static void
launch_commands_class_init(
	LaunchCommandsClass *klass
){
	G_OBJECT_CLASS(klass)->finalize = launch_commands_finalize;

	/**
	 * LaunchCommands::ran:
	 * @self: the registry
	 * @name: the command that ran successfully
	 *
	 * Emitted after a command succeeded (for "repeat last command" and
	 * event streams).
	 */
	command_signals[CMD_SIGNAL_RAN] = g_signal_new("ran", G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_LAST, 0, NULL, NULL,
	                                               NULL, G_TYPE_NONE, 1, G_TYPE_STRING);
}

static void
launch_commands_init(
	LaunchCommands *self
){
	self->commands = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, command_entry_free);
}

/**
 * launch_commands_new:
 *
 * Returns: (transfer full): an empty registry
 */
LaunchCommands *
launch_commands_new(
	void
){
	return g_object_new(LAUNCH_TYPE_COMMANDS, NULL);
}

/**
 * launch_commands_register:
 * @self: a #LaunchCommands
 * @name: the command's name (lowercase words joined by '-')
 * @description: a one-line description for M-x and help
 * @func: (scope notified) (closure user_data) (destroy destroy): the
 *   implementation
 * @user_data: data for @func
 * @destroy: (nullable): frees @user_data when the command is replaced or
 *   the registry goes
 *
 * Registers (or replaces) a command.
 */
void
launch_commands_register(
	LaunchCommands    *self,
	const gchar       *name,
	const gchar       *description,
	LaunchCommandFunc  func,
	gpointer           user_data,
	GDestroyNotify     destroy
){
	CommandEntry *entry;

	g_return_if_fail(LAUNCH_IS_COMMANDS(self));
	g_return_if_fail(name != NULL && *name != '\0');
	g_return_if_fail(func != NULL);

	entry = g_new0(CommandEntry, 1);
	entry->description = g_strdup(description != NULL ? description : "");
	entry->func = func;
	entry->user_data = user_data;
	entry->destroy = destroy;
	g_hash_table_replace(self->commands, g_strdup(name), entry);
}

/**
 * launch_commands_unregister:
 * @self: a #LaunchCommands
 * @name: a command name
 *
 * Returns: %TRUE if the command existed
 */
gboolean
launch_commands_unregister(
	LaunchCommands *self,
	const gchar    *name
){
	g_return_val_if_fail(LAUNCH_IS_COMMANDS(self), FALSE);
	return name != NULL && g_hash_table_remove(self->commands, name);
}

/**
 * launch_commands_has:
 * @self: a #LaunchCommands
 * @name: a command name
 *
 * Returns: whether @name is registered
 */
gboolean
launch_commands_has(
	LaunchCommands *self,
	const gchar    *name
){
	g_return_val_if_fail(LAUNCH_IS_COMMANDS(self), FALSE);
	return name != NULL && g_hash_table_contains(self->commands, name);
}

/**
 * launch_commands_run:
 * @self: a #LaunchCommands
 * @name: a command name
 * @argument: (nullable): an argument for the command
 * @error: return location for a #GError
 *
 * Returns: %TRUE if the command ran and succeeded; an unknown command is
 *   %LAUNCH_ERROR_NOT_FOUND
 */
gboolean
launch_commands_run(
	LaunchCommands  *self,
	const gchar     *name,
	const gchar     *argument,
	GError         **error
){
	g_autoptr(LaunchCommands) keep = NULL;
	CommandEntry *entry;

	g_return_val_if_fail(LAUNCH_IS_COMMANDS(self), FALSE);

	entry = name != NULL ? g_hash_table_lookup(self->commands, name) : NULL;
	if (entry == NULL)
	{
		g_set_error(error, LAUNCH_ERROR, LAUNCH_ERROR_NOT_FOUND, "no command \"%s\"", name != NULL ? name : "");
		return FALSE;
	}
	/* a command may destroy the registry's owner ("quit" closes the
	 * window): keep the registry alive until "ran" was emitted */
	keep = g_object_ref(self);
	if (!entry->func(argument, entry->user_data, error))
		return FALSE;
	g_signal_emit(self, command_signals[CMD_SIGNAL_RAN], 0, name);
	return TRUE;
}

/**
 * launch_commands_list:
 * @self: a #LaunchCommands
 *
 * Returns: (transfer full) (array zero-terminated=1): every command name,
 *   sorted
 */
gchar **
launch_commands_list(
	LaunchCommands *self
){
	GPtrArray *names;
	GHashTableIter iter;
	gpointer key;

	g_return_val_if_fail(LAUNCH_IS_COMMANDS(self), NULL);

	names = g_ptr_array_new();
	g_hash_table_iter_init(&iter, self->commands);
	while (g_hash_table_iter_next(&iter, &key, NULL))
		g_ptr_array_add(names, g_strdup(key));
	g_ptr_array_sort(names, (GCompareFunc)g_strcmp0);
	g_ptr_array_add(names, NULL);
	return (gchar **)g_ptr_array_free(names, FALSE);
}

/**
 * launch_commands_get_description:
 * @self: a #LaunchCommands
 * @name: a command name
 *
 * Returns: (transfer none) (nullable): its description
 */
const gchar *
launch_commands_get_description(
	LaunchCommands *self,
	const gchar    *name
){
	CommandEntry *entry;

	g_return_val_if_fail(LAUNCH_IS_COMMANDS(self), NULL);
	entry = name != NULL ? g_hash_table_lookup(self->commands, name) : NULL;
	return entry != NULL ? entry->description : NULL;
}

/* -- candidates and matching ---------------------------------------------------- */

G_DEFINE_BOXED_TYPE(LaunchCandidate, launch_candidate, launch_candidate_copy, launch_candidate_free)

/**
 * launch_candidate_new:
 * @id: what accepting returns
 * @label: what is shown and matched
 * @detail: (nullable): a second column
 *
 * Returns: (transfer full): a candidate
 */
LaunchCandidate *
launch_candidate_new(
	const gchar *id,
	const gchar *label,
	const gchar *detail
){
	LaunchCandidate *candidate;

	candidate = g_new0(LaunchCandidate, 1);
	candidate->id = g_strdup(id);
	candidate->label = g_strdup(label);
	candidate->detail = g_strdup(detail);
	return candidate;
}

/**
 * launch_candidate_copy:
 * @candidate: a #LaunchCandidate
 *
 * Returns: (transfer full): a copy
 */
LaunchCandidate *
launch_candidate_copy(
	const LaunchCandidate *candidate
){
	g_return_val_if_fail(candidate != NULL, NULL);
	return launch_candidate_new(candidate->id, candidate->label, candidate->detail);
}

/**
 * launch_candidate_free:
 * @candidate: (nullable): a #LaunchCandidate
 */
void
launch_candidate_free(
	LaunchCandidate *candidate
){
	if (candidate == NULL)
		return;
	g_free(candidate->id);
	g_free(candidate->label);
	g_free(candidate->detail);
	g_free(candidate);
}

/**
 * launch_fuzzy_match:
 * @pattern: (nullable): what was typed
 * @text: what is matched
 *
 * Orderless matching, like vertico with orderless: every space-separated
 * word of @pattern must occur in @text, in any order, ignoring case.  An
 * empty pattern matches everything.
 *
 * Returns: %TRUE if @text matches
 */
gboolean
launch_fuzzy_match(
	const gchar *pattern,
	const gchar *text
){
	g_auto(GStrv) words = NULL;
	g_autofree gchar *folded = NULL;
	guint i;

	if (pattern == NULL || *pattern == '\0')
		return TRUE;
	if (text == NULL)
		return FALSE;
	folded = g_utf8_casefold(text, -1);
	words = g_strsplit(pattern, " ", -1);
	for (i = 0; words[i] != NULL; i++)
	{
		g_autofree gchar *word = NULL;

		if (*words[i] == '\0')
			continue;
		word = g_utf8_casefold(words[i], -1);
		if (strstr(folded, word) == NULL)
			return FALSE;
	}
	return TRUE;
}

/* -- LaunchMinibuffer ---------------------------------------------------------- */

/**
 * LaunchMinibuffer:
 *
 * The state of an Emacs-style minibuffer, toolkit-neutral: a prompt, the
 * text typed, candidates filtered with launch_fuzzy_match() and a
 * selection.  A frontend draws it (following #LaunchMinibuffer::changed)
 * and feeds it keys while it is active; the result arrives as
 * #LaunchMinibuffer::accepted with the purpose given to
 * launch_minibuffer_read().  It also shows short messages in the echo
 * area.
 */
struct _LaunchMinibuffer
{
	GObject    parent_instance;

	gboolean   active;
	gboolean   require_match;
	gchar     *purpose;
	gchar     *prompt;
	GString   *input;
	GPtrArray *candidates;  /* owned LaunchCandidate */
	GPtrArray *matches;     /* borrowed from @candidates */
	guint      selected;
	gchar     *message;
};

G_DEFINE_FINAL_TYPE(LaunchMinibuffer, launch_minibuffer, G_TYPE_OBJECT)

enum
{
	MB_SIGNAL_CHANGED,
	MB_SIGNAL_ACCEPTED,
	MB_SIGNAL_CANCELLED,
	MB_N_SIGNALS
};

static guint mb_signals[MB_N_SIGNALS];

static void
launch_minibuffer_finalize(
	GObject *object
){
	LaunchMinibuffer *self;

	self = LAUNCH_MINIBUFFER(object);
	g_free(self->purpose);
	g_free(self->prompt);
	g_free(self->message);
	g_string_free(self->input, TRUE);
	g_ptr_array_unref(self->matches);
	g_ptr_array_unref(self->candidates);
	G_OBJECT_CLASS(launch_minibuffer_parent_class)->finalize(object);
}

static void
launch_minibuffer_class_init(
	LaunchMinibufferClass *klass
){
	G_OBJECT_CLASS(klass)->finalize = launch_minibuffer_finalize;

	/**
	 * LaunchMinibuffer::changed:
	 * @self: the minibuffer
	 *
	 * Emitted when anything shown changed: activity, prompt, input,
	 * matches, selection or the message.
	 */
	mb_signals[MB_SIGNAL_CHANGED] = g_signal_new("changed", G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_LAST, 0, NULL,
	                                             NULL, NULL, G_TYPE_NONE, 0);
	/**
	 * LaunchMinibuffer::accepted:
	 * @self: the minibuffer
	 * @purpose: the purpose given to launch_minibuffer_read()
	 * @value: the selected candidate's id, or the typed text when nothing
	 *   matched and a match is not required
	 *
	 * Emitted when RET accepted a value.  The minibuffer is already
	 * inactive, so a handler may open another prompt.
	 */
	mb_signals[MB_SIGNAL_ACCEPTED] = g_signal_new("accepted", G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_LAST, 0, NULL,
	                                              NULL, NULL, G_TYPE_NONE, 2, G_TYPE_STRING, G_TYPE_STRING);
	/**
	 * LaunchMinibuffer::cancelled:
	 * @self: the minibuffer
	 * @purpose: the purpose given to launch_minibuffer_read()
	 *
	 * Emitted when C-g or Escape closed the prompt.
	 */
	mb_signals[MB_SIGNAL_CANCELLED] = g_signal_new("cancelled", G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_LAST, 0,
	                                               NULL, NULL, NULL, G_TYPE_NONE, 1, G_TYPE_STRING);
}

static void
launch_minibuffer_init(
	LaunchMinibuffer *self
){
	self->input = g_string_new(NULL);
	self->candidates = g_ptr_array_new_with_free_func((GDestroyNotify)launch_candidate_free);
	self->matches = g_ptr_array_new();
}

/**
 * launch_minibuffer_new:
 *
 * Returns: (transfer full): an inactive minibuffer
 */
LaunchMinibuffer *
launch_minibuffer_new(
	void
){
	return g_object_new(LAUNCH_TYPE_MINIBUFFER, NULL);
}

/* recomputes the matches for the current input; keeps the selection in range */
static void
refilter(
	LaunchMinibuffer *self
){
	guint i;

	g_ptr_array_set_size(self->matches, 0);
	for (i = 0; i < self->candidates->len; i++)
	{
		LaunchCandidate *candidate = g_ptr_array_index(self->candidates, i);

		if (launch_fuzzy_match(self->input->str, candidate->label) ||
		    (candidate->detail != NULL && launch_fuzzy_match(self->input->str, candidate->detail)))
			g_ptr_array_add(self->matches, candidate);
	}
	if (self->selected >= self->matches->len)
		self->selected = self->matches->len > 0 ? self->matches->len - 1 : 0;
}

static void
emit_changed(
	LaunchMinibuffer *self
){
	g_signal_emit(self, mb_signals[MB_SIGNAL_CHANGED], 0);
}

/**
 * launch_minibuffer_read:
 * @self: a #LaunchMinibuffer
 * @purpose: an id the caller recognises in ::accepted ("find-item")
 * @prompt: the prompt ("Launch: ")
 * @candidates: (nullable) (element-type LaunchCandidate) (transfer full):
 *   the choices; %NULL for free text
 * @require_match: whether RET needs a matching candidate
 *
 * Opens a prompt, replacing any open one (which is cancelled first).
 */
void
launch_minibuffer_read(
	LaunchMinibuffer *self,
	const gchar      *purpose,
	const gchar      *prompt,
	GPtrArray        *candidates,
	gboolean          require_match
){
	guint i;

	g_return_if_fail(LAUNCH_IS_MINIBUFFER(self));

	if (self->active)
		launch_minibuffer_cancel(self);
	g_free(self->purpose);
	self->purpose = g_strdup(purpose);
	g_free(self->prompt);
	self->prompt = g_strdup(prompt != NULL ? prompt : "");
	g_string_truncate(self->input, 0);
	g_ptr_array_set_size(self->matches, 0);
	g_ptr_array_set_size(self->candidates, 0);
	if (candidates != NULL)
	{
		for (i = 0; i < candidates->len; i++)
			g_ptr_array_add(self->candidates, launch_candidate_copy(g_ptr_array_index(candidates, i)));
		g_ptr_array_unref(candidates);
	}
	self->require_match = require_match;
	self->selected = 0;
	self->active = TRUE;
	g_clear_pointer(&self->message, g_free);
	refilter(self);
	emit_changed(self);
}

/**
 * launch_minibuffer_is_active:
 * @self: a #LaunchMinibuffer
 *
 * Returns: whether a prompt is open
 */
gboolean
launch_minibuffer_is_active(
	LaunchMinibuffer *self
){
	g_return_val_if_fail(LAUNCH_IS_MINIBUFFER(self), FALSE);
	return self->active;
}

/**
 * launch_minibuffer_get_purpose:
 * @self: a #LaunchMinibuffer
 *
 * Returns: (transfer none) (nullable): the open prompt's purpose
 */
const gchar *
launch_minibuffer_get_purpose(
	LaunchMinibuffer *self
){
	g_return_val_if_fail(LAUNCH_IS_MINIBUFFER(self), NULL);
	return self->purpose;
}

/**
 * launch_minibuffer_get_prompt:
 * @self: a #LaunchMinibuffer
 *
 * Returns: (transfer none): the prompt
 */
const gchar *
launch_minibuffer_get_prompt(
	LaunchMinibuffer *self
){
	g_return_val_if_fail(LAUNCH_IS_MINIBUFFER(self), NULL);
	return self->prompt != NULL ? self->prompt : "";
}

/**
 * launch_minibuffer_get_input:
 * @self: a #LaunchMinibuffer
 *
 * Returns: (transfer none): the text typed
 */
const gchar *
launch_minibuffer_get_input(
	LaunchMinibuffer *self
){
	g_return_val_if_fail(LAUNCH_IS_MINIBUFFER(self), NULL);
	return self->input->str;
}

/**
 * launch_minibuffer_set_input:
 * @self: a #LaunchMinibuffer
 * @input: the new text
 *
 * Replaces the typed text (a frontend with its own text entry).
 */
void
launch_minibuffer_set_input(
	LaunchMinibuffer *self,
	const gchar      *input
){
	g_return_if_fail(LAUNCH_IS_MINIBUFFER(self));
	g_string_assign(self->input, input != NULL ? input : "");
	self->selected = 0;
	refilter(self);
	emit_changed(self);
}

/**
 * launch_minibuffer_get_matches:
 * @self: a #LaunchMinibuffer
 *
 * Returns: (transfer none) (element-type LaunchCandidate): the candidates
 *   matching the input, in their original order
 */
GPtrArray *
launch_minibuffer_get_matches(
	LaunchMinibuffer *self
){
	g_return_val_if_fail(LAUNCH_IS_MINIBUFFER(self), NULL);
	return self->matches;
}

/**
 * launch_minibuffer_get_selected:
 * @self: a #LaunchMinibuffer
 *
 * Returns: the index of the selected match
 */
guint
launch_minibuffer_get_selected(
	LaunchMinibuffer *self
){
	g_return_val_if_fail(LAUNCH_IS_MINIBUFFER(self), 0);
	return self->selected;
}

/**
 * launch_minibuffer_select:
 * @self: a #LaunchMinibuffer
 * @index: a match index (clamped)
 */
void
launch_minibuffer_select(
	LaunchMinibuffer *self,
	guint             index
){
	g_return_if_fail(LAUNCH_IS_MINIBUFFER(self));
	if (self->matches->len == 0)
		return;
	self->selected = MIN(index, self->matches->len - 1);
	emit_changed(self);
}

/**
 * launch_minibuffer_accept:
 * @self: a #LaunchMinibuffer
 *
 * RET: accepts the selected match (or the typed text when no candidate
 * matches and none is required).
 */
void
launch_minibuffer_accept(
	LaunchMinibuffer *self
){
	g_autofree gchar *purpose = NULL;
	g_autofree gchar *value = NULL;

	g_return_if_fail(LAUNCH_IS_MINIBUFFER(self));

	if (!self->active)
		return;
	if (self->matches->len > 0)
		value = g_strdup(((LaunchCandidate *)g_ptr_array_index(self->matches, self->selected))->id);
	else if (!self->require_match)
		value = g_strdup(self->input->str);
	else
	{
		launch_minibuffer_message(self, "No match");
		return;
	}
	purpose = g_steal_pointer(&self->purpose);
	self->active = FALSE;
	emit_changed(self);
	g_signal_emit(self, mb_signals[MB_SIGNAL_ACCEPTED], 0, purpose, value);
}

/**
 * launch_minibuffer_cancel:
 * @self: a #LaunchMinibuffer
 *
 * C-g: closes the prompt.
 */
void
launch_minibuffer_cancel(
	LaunchMinibuffer *self
){
	g_autofree gchar *purpose = NULL;

	g_return_if_fail(LAUNCH_IS_MINIBUFFER(self));

	if (!self->active)
		return;
	purpose = g_steal_pointer(&self->purpose);
	self->active = FALSE;
	emit_changed(self);
	g_signal_emit(self, mb_signals[MB_SIGNAL_CANCELLED], 0, purpose);
}

/**
 * launch_minibuffer_handle_key:
 * @self: a #LaunchMinibuffer
 * @key: a key name (launch_key_name())
 * @ch: the character typed, or 0
 *
 * The prompt's keys, vertico-style: C-n/C-j/<down> and C-p/C-k/<up> move,
 * TAB completes to the selection, RET accepts, C-g/ESC cancel, DEL
 * deletes, C-u clears, printing characters insert.
 *
 * Returns: %TRUE if the key was consumed (always, while active)
 */
gboolean
launch_minibuffer_handle_key(
	LaunchMinibuffer *self,
	const gchar      *key,
	gunichar          ch
){
	g_return_val_if_fail(LAUNCH_IS_MINIBUFFER(self), FALSE);

	if (!self->active || key == NULL)
		return FALSE;
	if (g_strcmp0(key, "C-n") == 0 || g_strcmp0(key, "C-j") == 0 || g_strcmp0(key, "<down>") == 0)
	{
		if (self->matches->len > 0)
			launch_minibuffer_select(self, (self->selected + 1) % self->matches->len);
	}
	else if (g_strcmp0(key, "C-p") == 0 || g_strcmp0(key, "C-k") == 0 || g_strcmp0(key, "<up>") == 0)
	{
		if (self->matches->len > 0)
			launch_minibuffer_select(self, self->selected == 0 ? self->matches->len - 1 : self->selected - 1);
	}
	else if (g_strcmp0(key, "RET") == 0)
		launch_minibuffer_accept(self);
	else if (g_strcmp0(key, "C-g") == 0 || g_strcmp0(key, "ESC") == 0)
		launch_minibuffer_cancel(self);
	else if (g_strcmp0(key, "TAB") == 0)
	{
		if (self->matches->len > 0)
			launch_minibuffer_set_input(self, ((LaunchCandidate *)g_ptr_array_index(self->matches, self->selected))->label);
	}
	else if (g_strcmp0(key, "DEL") == 0)
	{
		if (self->input->len > 0)
		{
			const gchar *last = g_utf8_find_prev_char(self->input->str, self->input->str + self->input->len);

			g_string_truncate(self->input, (gsize)(last - self->input->str));
			self->selected = 0;
			refilter(self);
			emit_changed(self);
		}
	}
	else if (g_strcmp0(key, "C-u") == 0)
		launch_minibuffer_set_input(self, "");
	else if (ch != 0 && g_unichar_isprint(ch) && strchr(key, '-') == NULL)
	{
		g_string_append_unichar(self->input, ch);
		self->selected = 0;
		refilter(self);
		emit_changed(self);
	}
	else if (g_strcmp0(key, "SPC") == 0)
	{
		g_string_append_c(self->input, ' ');
		refilter(self);
		emit_changed(self);
	}
	else if (ch == '-' && g_strcmp0(key, "-") == 0)
	{
		g_string_append_c(self->input, '-');
		refilter(self);
		emit_changed(self);
	}
	return TRUE;
}

/**
 * launch_minibuffer_message:
 * @self: a #LaunchMinibuffer
 * @text: (nullable): a message for the echo area; %NULL clears it
 *
 * Shows a short message ("Launched Hades").  The frontend decides how
 * long it stays.
 */
void
launch_minibuffer_message(
	LaunchMinibuffer *self,
	const gchar      *text
){
	g_return_if_fail(LAUNCH_IS_MINIBUFFER(self));
	g_free(self->message);
	self->message = g_strdup(text);
	emit_changed(self);
}

/**
 * launch_minibuffer_get_message:
 * @self: a #LaunchMinibuffer
 *
 * Returns: (transfer none) (nullable): the echo-area message
 */
const gchar *
launch_minibuffer_get_message(
	LaunchMinibuffer *self
){
	g_return_val_if_fail(LAUNCH_IS_MINIBUFFER(self), NULL);
	return self->message;
}
