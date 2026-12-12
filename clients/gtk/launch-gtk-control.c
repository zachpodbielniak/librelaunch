/* launch-gtk-control.c - control methods of a primary GTK instance
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * When the GTK client is the primary instance it adds `ui.*` methods
 * (show, select, open) and `commands.*` (the window's named commands,
 * the same ones keys and M-x run) to the library's methods.  Methods act
 * on the most recently used main window and create one when there is
 * none, so `librelaunchctl ui show` works after the window was closed
 * with ui.keep_running on.
 */

#include "launch-gtk-private.h"

/* the main window, created when none exists */
static LaunchGtkWindow *
main_window(
	GtkApplication *application
){
	GList *l;

	for (l = gtk_application_get_windows(application); l != NULL; l = l->next)
	{
		if (LAUNCH_IS_GTK_WINDOW(l->data))
			return l->data;
	}
	g_application_activate(G_APPLICATION(application));
	for (l = gtk_application_get_windows(application); l != NULL; l = l->next)
	{
		if (LAUNCH_IS_GTK_WINDOW(l->data))
			return l->data;
	}
	return NULL;
}

static JsonNode *
shown_node(
	gboolean shown
){
	JsonObject *object = json_object_new();
	JsonNode *node = json_node_new(JSON_NODE_OBJECT);

	json_object_set_boolean_member(object, "shown", shown);
	json_node_take_object(node, object);
	return node;
}

/* ui.show: raise the window (a second `librelaunch` calls this) */
static void
m_ui_show(
	LaunchControlServer     *server,
	LaunchControlInvocation *inv,
	gpointer                 user_data
){
	LaunchGtkWindow *window;

	(void)server;
	window = main_window(user_data);
	if (window != NULL)
		gtk_window_present(GTK_WINDOW(window));
	launch_control_invocation_return_value(inv, shown_node(window != NULL));
}

/* the item of the "item" parameter, or NULL after answering */
static LaunchItem *
param_item(
	LaunchControlServer     *server,
	LaunchControlInvocation *inv
){
	g_autoptr(GError) error = NULL;
	const gchar *name;
	LaunchItem *item;

	name = launch_control_invocation_get_string(inv, "item", TRUE, &error);
	item = name != NULL ? launch_library_lookup(launch_app_get_library(launch_control_server_get_app(server)), name, &error)
	                    : NULL;
	if (item == NULL)
		launch_control_invocation_return_error(inv, error);
	return item;
}

/* ui.select {item}: select it in the current view and raise the window */
static void
m_ui_select(
	LaunchControlServer     *server,
	LaunchControlInvocation *inv,
	gpointer                 user_data
){
	LaunchGtkWindow *window;
	LaunchItem *item;
	gboolean selected;

	item = param_item(server, inv);
	if (item == NULL)
		return;
	window = main_window(user_data);
	selected = window != NULL && launch_gtk_window_select_item(window, item);
	if (window != NULL)
		gtk_window_present(GTK_WINDOW(window));
	launch_control_invocation_return_value(inv, json_node_init_boolean(json_node_alloc(), selected));
}

/* ui.open {item}: open the item's page */
static void
m_ui_open(
	LaunchControlServer     *server,
	LaunchControlInvocation *inv,
	gpointer                 user_data
){
	LaunchGtkWindow *window;
	LaunchItem *item;

	item = param_item(server, inv);
	if (item == NULL)
		return;
	window = main_window(user_data);
	if (window == NULL)
	{
		launch_control_invocation_return_error_literal(inv, LAUNCH_ERROR_FAILED, "no window");
		return;
	}
	launch_gtk_window_show_detail(window, item);
	gtk_window_present(GTK_WINDOW(window));
	launch_control_invocation_return_value(inv, json_node_init_boolean(json_node_alloc(), TRUE));
}

/* commands.list: the window's commands with descriptions */
static void
m_commands_list(
	LaunchControlServer     *server,
	LaunchControlInvocation *inv,
	gpointer                 user_data
){
	LaunchGtkWindow *window;
	LaunchCommands *commands;
	JsonArray *array;
	JsonNode *node;
	guint i;

	(void)server;
	window = main_window(user_data);
	array = json_array_new();
	if (window != NULL)
	{
		g_auto(GStrv) names = NULL;

		commands = launch_gtk_window_get_commands(window);
		names = launch_commands_list(commands);
		for (i = 0; names[i] != NULL; i++)
		{
			JsonObject *object = json_object_new();

			json_object_set_string_member(object, "name", names[i]);
			json_object_set_string_member(object, "description", launch_commands_get_description(commands, names[i]));
			json_array_add_object_element(array, object);
		}
	}
	node = json_node_new(JSON_NODE_ARRAY);
	json_node_take_array(node, array);
	launch_control_invocation_return_value(inv, node);
}

/* commands.run {command, argument}: as if bound to a key */
static void
m_commands_run(
	LaunchControlServer     *server,
	LaunchControlInvocation *inv,
	gpointer                 user_data
){
	g_autoptr(GError) error = NULL;
	LaunchGtkWindow *window;
	const gchar *command;

	(void)server;
	command = launch_control_invocation_get_string(inv, "command", TRUE, &error);
	if (command == NULL)
	{
		launch_control_invocation_return_error(inv, error);
		return;
	}
	window = main_window(user_data);
	if (window == NULL)
	{
		launch_control_invocation_return_error_literal(inv, LAUNCH_ERROR_FAILED, "no window");
		return;
	}
	if (!launch_commands_run(launch_gtk_window_get_commands(window), command,
	                         launch_control_invocation_get_string(inv, "argument", FALSE, NULL), &error))
	{
		launch_control_invocation_return_error(inv, error);
		return;
	}
	launch_control_invocation_return_value(inv, json_node_init_boolean(json_node_alloc(), TRUE));
}

/**
 * launch_gtk_control_register:
 * @application: the GTK application
 * @server: the control server this process serves
 *
 * Adds the GTK client's methods.
 */
void
launch_gtk_control_register(
	GtkApplication      *application,
	LaunchControlServer *server
){
	launch_control_server_register_method(server, "ui.show", "Raise the window (create one if closed)", m_ui_show,
	                                      application, NULL);
	launch_control_server_register_method(server, "ui.select", "Select an item in the window: {item}", m_ui_select,
	                                      application, NULL);
	launch_control_server_register_method(server, "ui.open", "Open an item's page: {item}", m_ui_open, application, NULL);
	launch_control_server_register_method(server, "commands.list", "The window's named commands", m_commands_list,
	                                      application, NULL);
	launch_control_server_register_method(server, "commands.run", "Run a named command: {command, argument}",
	                                      m_commands_run, application, NULL);
}
