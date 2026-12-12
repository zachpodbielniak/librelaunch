-- hello-lua: an example librelaunch plugin (SPDX-License-Identifier: AGPL-3.0-or-later)
--
-- Enable it in config.yaml:
--   plugins:
--     enable: [hello-lua]
--     grants: ["hello-lua:write"]
--
-- The script runs once when loaded; register() runs right after, the only
-- time commands and providers may be added.  Hooks are on_HOOK functions.

function register()
	launch.register_command("launches", "How many times each item was launched since this plugin was enabled")

	-- a provider from a script: two items that run echo
	launch.register_provider{
		id = "hello",
		name = "Hello (example)",
		scan = function()
			return {
				{ ref = "hi", title = "Say Hi", kind = "app" },
				{ ref = "bye", title = "Say Bye", kind = "app" },
			}
		end,
		command = function(ref, title)
			return { "echo", "hello-lua says " .. ref }
		end,
	}
end

-- new games get a tag (needs the "write" capability)
function on_item_added(ev)
	if ev.kind == "game" then
		launch.tag(ev.id, launch.setting("new_tag") or "new")
	end
end

-- refuse items tagged "broken"; mark everything else for the program
function on_before_launch(ev)
	for _, tag in ipairs(ev.tags) do
		if tag == "broken" then
			return { veto = "it is tagged broken" }
		end
	end
	return { env = { LIBRELAUNCH_HELLO_LUA = "1" } }
end

-- count launches in the plugin's private storage
function on_session_ended(ev)
	local count = tonumber(launch.storage_get(ev.id) or "0") + 1
	launch.storage_set(ev.id, tostring(count))
	launch.log(ev.title .. " exited (" .. tostring(ev.exit_status) .. "), launch " .. count)
end

function on_command(ev)
	if ev.command == "launches" then
		local item = launch.item(ev.argument)
		if item == nil then
			return "no such item: " .. ev.argument
		end
		return item.title .. ": " .. (launch.storage_get(item.id) or "0")
	end
end
