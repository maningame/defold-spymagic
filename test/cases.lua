-- Test cases of the spymagic Lua module on the host (test/host.sh): the extension runs with the engine and
-- the network replaced by mocks (test/host_sdk.h, test/host/spymagic_host.cpp), and `mock` drives launches,
-- time and server answers. Byte escapes are decimal: Lua 5.1 has no \x.

local M = {}

local UUID = "6F1C2B3A-4D5E-4F60-8A7B-9C0D1E2F3A4B"

function M.run(log, dir)
	local passed, failed = 0, 0
	local current = ""

	local function check(name, ok, detail)
		if ok then
			passed = passed + 1
			return
		end

		failed = failed + 1

		if failed <= 40 then
			log("FAIL [" .. current .. "] " .. name .. (detail and (": " .. tostring(detail)) or ""))
		end
	end

	local storage = dir .. "/Host Game-spymagic"

	-- sys.get_save_file of the engine, for the default queue file
	sys = {
		get_save_file = function(app, name)
			return dir .. "/" .. app .. "-" .. name
		end,
	}

	local launched = false

	local function fresh(config)
		if launched then
			mock.quit()
		end

		os.remove(storage)
		os.remove(dir .. "/explicit")
		mock.config("project.title", "Host Game")
		mock.config("project.version", "2.3.4")
		mock.config("spymagic.token", "5.secret")
		mock.config("spymagic.url", nil)
		mock.config("spymagic.cookies", nil)

		for key, value in pairs(config or {}) do
			mock.config(key, value)
		end

		mock.logs()
		mock.launch()
		launched = true
	end

	-- Started, with the init request answered: the next request can go
	local function start(options)
		options = options or {}
		options.uuid = options.uuid or UUID
		check("start", spymagic.init(options))
		mock.answer(mock.requests()[1].id, 204)
		mock.update()
	end

	local function names(request)
		local body = mock.decode(request.body)
		local list = {}

		for _, event in ipairs(body.events) do
			table.insert(list, event.event)
		end

		return table.concat(list, ","), body
	end

	local function case(name, f)
		current = name
		local ok, err = pcall(f)
		check("runs", ok, err)
	end

	case("module", function()
		fresh()
		check("version", spymagic.VERSION == "1.0.2")
		check("consent constants", spymagic.CONSENT_PENDING == 0 and spymagic.CONSENT_GRANTED == 1 and spymagic.CONSENT_DENIED == 2)

		for _, name in ipairs({ "init", "track", "register", "auth", "set_user", "set_platform", "set_consent",
			"set_enabled", "flush", "set_listener", "get_stats" }) do
			check(name, type(spymagic[name]) == "function")
		end
	end)

	case("init refusals", function()
		fresh()
		local function refused(options, part)
			local ok, err = spymagic.init(options)
			check(tostring(part), ok == false and type(err) == "string" and err:find(part, 1, true) ~= nil, err)
		end

		refused(nil, "options must be a table")
		refused({ uuid = "null" }, "RFC 4122")
		refused({ uuid = "6f1c2b3a-4d5e-7f60-8a7b-9c0d1e2f3a4b" }, "RFC 4122")
		refused({ uuid = 5 }, "must be strings")
		refused({ uuid = UUID, platform = 128 }, "platform must be")
		refused({ uuid = UUID, platform = 1.5 }, "platform must be")
		refused({ uuid = UUID, user_id = -1 }, "user_id")
		refused({ uuid = UUID, consent = 9 }, "consent must be")
		refused({ uuid = UUID, detail = "x" }, "detail must be a table")
		mock.update(100)
		check("nothing sent", #mock.requests() == 0)
		check("not started", spymagic.get_stats().started == false)
	end)

	case("init", function()
		fresh()
		check("init", spymagic.init({ uuid = UUID, platform = 16, detail = { language = "ru", version = "game" } }))
		local requests = mock.requests()
		check("init goes at once", #requests == 1)
		local list, body = names(requests[1])
		check("init event", list == "init", list)
		check("envelope, uuid as given", body.format == 1 and body.uuid == UUID and body.platform == 16 and body.user_id == 0)
		local event = body.events[1]
		check("sid and time", event.sid == 1 and event.time == mock.wall())
		check("detail: game fields override the SDK ones", event.detail.language == "ru" and event.detail.version == "game")
		check("not keepalive on native", requests[1].keepalive == false)

		local settings = mock.settings()
		check("default url", settings.url == "https://spymagic.pro/track/", settings.url)
		check("token from game.project", settings.token == "5.secret")
		check("user agent", settings.user_agent == "Host Game/2.3.4 SpyMagic/1.0.2 (unknown)", settings.user_agent)
		check("cookies on by default", settings.cookies == true)
		check("started", spymagic.get_stats().started == true)
	end)

	case("send_init false", function()
		fresh()
		check("init", spymagic.init({ uuid = UUID, send_init = false }))
		mock.update(100)
		check("no init event", #mock.requests() == 0)
		spymagic.set_platform(9)
		spymagic.track("init", { language = "en" }, true)
		mock.update()
		local list, body = names(mock.requests()[1])
		check("the game's init with the platform it learned", list == "init" and body.platform == 9, list)
		check("same uuid in lowercase is the same device", spymagic.init({ uuid = UUID:lower() }))
	end)

	case("init version and overrides", function()
		fresh({ ["spymagic.cookies"] = "0" })
		check("init", spymagic.init({ uuid = UUID, url = "https://other.test/t/", token = "9.x" }))
		local _, body = names(mock.requests()[1])
		check("version from project.version", body.events[1].detail.version == "2.3.4")
		local settings = mock.settings()
		check("url and token from options", settings.url == "https://other.test/t/" and settings.token == "9.x")
		check("cookies off from game.project", settings.cookies == false)
	end)

	case("empty token warns", function()
		fresh({ ["spymagic.token"] = "" })
		local logs = table.concat(mock.logs(), "\n")
		check("warning", logs:find("spymagic.token is empty", 1, true) ~= nil, logs)
	end)

	case("events before init", function()
		fresh()
		check("track before init", spymagic.track("early", { n = 1 }))
		mock.update(100)
		check("nothing goes before init", #mock.requests() == 0)
		spymagic.init({ uuid = UUID, platform = 7 })
		local list, body = names(mock.requests()[1])
		check("early events go with init", list == "early,init", list)
		check("and take its identity", body.platform == 7)
	end)

	case("track refusals", function()
		fresh()
		spymagic.init({ uuid = UUID })
		mock.requests()
		local reports = {}
		spymagic.set_listener(function(self, kind, info)
			table.insert(reports, { self = self, kind = kind, count = info.count, message = info.message })
		end)

		local function refused(part, ...)
			local ok, err = spymagic.track(...)
			check(part, ok == false and type(err) == "string" and err:find(part, 1, true) ~= nil, err)
		end

		local cycle = {}
		cycle.self = cycle

		refused("event name must be a string", 5)
		refused("detail must be a table", "click", "text")
		refused("event name is empty", "")
		refused("starts or ends with a space", "click ")
		refused("longer than 100 bytes", string.rep("a", 101))
		refused("control characters", "cl\9ick")
		refused("not valid UTF-8", "\208")
		refused("NaN or Infinity", "nan", { v = 0 / 0 })
		refused("NaN or Infinity", "inf", { v = math.huge })
		refused("sparse array", "sparse", { [1] = 1, [100] = 2 })
		refused("nesting", "cycle", cycle)
		refused("detail is not valid UTF-8", "bytes", { s = "\255" })
		refused("larger than 32768", "big", { s = string.rep("x", 32768) })

		check("good name of 100 bytes", spymagic.track(string.rep("a", 100)))
		check("UTF-8 name", spymagic.track("\208\186\208\187\208\184\208\186"))
		check("hashes and vectors become strings", spymagic.track("types", { f = print }))

		mock.update()
		check("reported on the 1st and the 10th", #reports == 2 and reports[1].count == 1 and reports[2].count == 10,
			#reports)
		check("kind and message", reports[1] and reports[1].kind == "invalid_event" and reports[1].self == nil and
			reports[1].message:find("empty", 1, true) ~= nil)
		-- The 10th refusal: wrong argument types are not reported, the rest are
		check("detail problems name the event", reports[2] and reports[2].message:find("UTF-8: bytes", 1, true) ~= nil,
			reports[2] and reports[2].message)
		local logs = table.concat(mock.logs(), "\n")
		check("reports go to the log too", logs:find("invalid_event (1)", 1, true) ~= nil, logs)
	end)

	case("detail is a snapshot", function()
		fresh()
		start()
		local detail = { n = 1 }
		spymagic.track("snap", detail)
		detail.n = 2
		spymagic.flush()
		local _, body = names(mock.requests()[1])
		check("value at the time of track", body.events[1].detail.n == 1)
	end)

	case("register and auth", function()
		fresh()
		start()

		check("register 0", spymagic.register(0) == false)
		check("register 1.5", spymagic.register(1.5) == false)
		check("register string", spymagic.register("7") == false)
		check("register with a bad detail", spymagic.register(7, "x") == false)
		spymagic.track("after_refusals", nil, true)
		mock.update()
		local request = mock.requests()[1]
		local _, body = names(request)
		check("refused register keeps the user", body.user_id == 0)
		mock.answer(request.id, 204)
		mock.update()

		check("register", spymagic.register(42, { name = "a" }))
		mock.update()
		request = mock.requests()[1]
		local list
		list, body = names(request)
		check("register goes at once with the user", list == "register" and body.user_id == 42, list)
		check("user id in detail", body.events[1].detail.user_id == 42 and body.events[1].detail.name == "a")
		mock.answer(request.id, 204)
		mock.update()

		check("auth", spymagic.auth(43))
		mock.update()
		list, body = names(mock.requests()[1])
		check("auth with user in detail", list == "auth" and body.user_id == 43 and body.events[1].detail.user_id == 43)
	end)

	case("set_user and set_platform", function()
		fresh()
		start()
		check("negative user", spymagic.set_user(-1) == false)
		check("huge user", spymagic.set_user(2 ^ 54) == false)
		check("platform 128", spymagic.set_platform(128) == false)
		check("platform string", spymagic.set_platform("3") == false)
		check("user", spymagic.set_user(9))
		check("platform", spymagic.set_platform(3))
		spymagic.track("e", nil, true)
		mock.update()
		local _, body = names(mock.requests()[1])
		check("following events carry them", body.user_id == 9 and body.platform == 3)
	end)

	case("batches", function()
		fresh()
		spymagic.init({ uuid = UUID })
		mock.answer(mock.requests()[1].id, 204)
		mock.update()

		for i = 1, 31 do
			spymagic.track("e" .. i)
		end

		mock.update()
		local requests = mock.requests()
		check("a full batch goes", #requests == 1 and #mock.decode(requests[1].body).events == 30)

		for i = 1, 40 do
			spymagic.track("more" .. i)
		end

		mock.update()
		check("one request at a time", #mock.requests() == 0)
		mock.answer(requests[1].id, 204)
		mock.update()
		requests = mock.requests()
		check("the next full batch after the answer", #requests == 1)
		mock.answer(requests[1].id, 204)
		mock.update()
		check("the rest waits", #mock.requests() == 0 and spymagic.get_stats().queued == 11)
		mock.update(30)
		requests = mock.requests()
		check("after 30 s", #requests == 1 and #mock.decode(requests[1].body).events == 11)
		mock.answer(requests[1].id, 204)
		mock.update()
		local stats = spymagic.get_stats()
		check("stats", stats.queued == 0 and stats.sent == 72 and stats.dropped == 0 and stats.in_flight == false)
	end)

	case("retries", function()
		fresh()
		spymagic.init({ uuid = UUID })
		local request = mock.requests()[1]
		mock.answer(request.id, 0)
		mock.update()
		check("no network: waits", #mock.requests() == 0)
		check("failure counted", spymagic.get_stats().failures == 1 and spymagic.get_stats().retry_in > 4.9)
		mock.update(4.9)
		check("not before 5 s", #mock.requests() == 0)
		mock.update(0.2)
		request = mock.requests()[1]
		check("retried", request ~= nil)
		mock.answer(request.id, 204)
		mock.update()
		check("delivered", spymagic.get_stats().sent == 1)
		check("last status", spymagic.get_stats().last_status == 204)
	end)

	case("rejected and unauthorized", function()
		fresh()
		local reports = {}
		spymagic.set_listener(function(_, kind, info)
			table.insert(reports, kind .. ": " .. info.message)
		end)
		spymagic.init({ uuid = UUID })
		mock.answer(mock.requests()[1].id, 400)
		mock.update()
		check("rejected reported with the names", reports[1] == "rejected: status 400, 1 events dropped: init", reports[1])
		check("dropped", spymagic.get_stats().dropped == 1 and spymagic.get_stats().queued == 0)

		spymagic.track("a", nil, true)
		mock.update()
		mock.answer(mock.requests()[1].id, 401)
		mock.update()
		check("unauthorized reported", reports[2] and reports[2]:find("unauthorized", 1, true) == 1, reports[2])
		spymagic.track("b", nil, true)
		spymagic.flush()
		mock.update(1000)
		check("sending stopped", #mock.requests() == 0)
		check("queue kept", spymagic.get_stats().queued == 2)
	end)

	case("queue file between launches", function()
		fresh()
		spymagic.init({ uuid = UUID, platform = 4 })
		spymagic.track("offline", { n = 1 })
		mock.answer(mock.requests()[1].id, 503)
		mock.update()
		mock.update(3)
		local saved = mock.file(storage)
		check("saved next to the game saves", saved ~= nil)
		check("format", saved and saved:find("^spymagic 1 0\n0 4 {\"sid\":1,\"event\":\"init\"") ~= nil, saved)

		mock.quit()
		launched = false
		mock.launch()
		launched = true
		spymagic.init({ uuid = UUID, platform = 4 })
		local list = names(mock.requests()[1])
		check("next launch sends the saved queue first", list == "init,offline,init", list)
		mock.answer(1, 204)
		mock.update()
		mock.update(3)
		check("file removed when everything is sent", mock.file(storage) == nil)

		fresh()
		spymagic.init({ uuid = UUID, storage = dir .. "/explicit" })
		spymagic.track("x")
		mock.update(3)
		check("storage option", mock.file(dir .. "/explicit") ~= nil and mock.file(storage) == nil)
	end)

	case("broken file", function()
		fresh()
		mock.quit()
		mock.write(storage, "garbage")
		mock.launch()
		local reports = {}
		spymagic.set_listener(function(_, kind, info)
			table.insert(reports, kind .. ": " .. info.message)
		end)
		check("starts anyway", spymagic.init({ uuid = UUID }))
		mock.update()
		check("reported", reports[1] and reports[1]:find("storage_error", 1, true) == 1, reports[1])
	end)

	case("background", function()
		fresh()
		spymagic.init({ uuid = UUID })
		mock.answer(mock.requests()[1].id, 204)
		mock.update()
		spymagic.track("bg")
		mock.update()
		check("plain event waits", #mock.requests() == 0)
		mock.event("started")
		mock.event("activate")
		mock.event("resize")
		check("other engine events send nothing", #mock.requests() == 0)
		mock.event("deactivate")
		local requests = mock.requests()
		check("goes when the app is in the background", #requests == 1 and names(requests[1]) == "bg")
		local saved = mock.file(storage)
		check("and is saved at once", saved and saved:find("\"bg\"", 1, true) ~= nil, saved)
		spymagic.track("bg2")
		mock.event("iconify")
		check("desktop iconify saves too", (mock.file(storage) or ""):find("bg2", 1, true) ~= nil)
	end)

	case("listener replaced from inside", function()
		fresh()
		spymagic.init({ uuid = UUID })
		local first, second = 0, 0
		spymagic.set_listener(function()
			first = first + 1
			spymagic.set_listener(function()
				second = second + 1
			end)
		end)
		-- A repeated problem is reported the 1st, 10th and 100th time
		local function invalid(times)
			for _ = 1, times do
				spymagic.track("")
			end

			mock.update()
		end

		invalid(1)
		invalid(9)
		check("the first listener once", first == 1, first)
		check("the next report to the new one", second == 1, second)
		spymagic.set_listener(function()
			spymagic.set_listener(nil)
		end)
		invalid(90)
		invalid(900)
		check("a listener may remove itself", second == 1, second)
	end)

	case("reboot", function()
		fresh()
		local calls = 0
		spymagic.set_listener(function()
			calls = calls + 1
		end)
		start()
		mock.reboot()
		check("same uuid again", spymagic.init({ uuid = UUID, user_id = 5 }))
		check("no second init", #mock.requests() == 0)
		local ok, err = spymagic.init({ uuid = "6f1c2b3a-4d5e-4f60-8a7b-000000000000" })
		check("another uuid refused", ok == false and err == "already started with another uuid", err)
		spymagic.track("")
		mock.update()
		check("old listener gone with the Lua state", calls == 0)
		spymagic.track("after", nil, true)
		mock.update()
		local _, body = names(mock.requests()[1])
		check("user from the second init", body.user_id == 5)
	end)

	case("consent", function()
		fresh()
		check("init pending", spymagic.init({ uuid = UUID, consent = spymagic.CONSENT_PENDING }))
		spymagic.track("waits")
		mock.update(100)
		check("pending: nothing sent", #mock.requests() == 0)
		check("pending: nothing saved", mock.file(storage) == nil)
		check("pending: kept in memory", spymagic.get_stats().queued == 2)

		check("grant", spymagic.set_consent(spymagic.CONSENT_GRANTED))
		mock.update()
		local requests = mock.requests()
		check("granted: what waited goes", #requests == 1 and names(requests[1]) == "init,waits")
		mock.update(3)
		check("granted: saved", mock.file(storage) ~= nil)

		check("deny", spymagic.set_consent(spymagic.CONSENT_DENIED))
		mock.update()
		check("denied: file erased", mock.file(storage) == nil)
		local ok, err = spymagic.track("nope")
		check("denied: nothing collected", ok == false and err == "no consent")
		check("bad consent", spymagic.set_consent(5) == false)
	end)

	case("enabled", function()
		fresh()
		spymagic.init({ uuid = UUID })
		mock.requests()
		spymagic.set_enabled(false)
		local ok, err = spymagic.track("off")
		check("disabled: refused", ok == false and err == "disabled")
		spymagic.set_enabled(true)
		check("enabled again", spymagic.track("on"))
	end)

	case("flush", function()
		fresh()
		spymagic.init({ uuid = UUID })
		mock.answer(mock.requests()[1].id, 204)
		mock.update()
		spymagic.track("f")
		spymagic.flush()
		local requests = mock.requests()
		check("flush sends without waiting for a frame", #requests == 1 and names(requests[1]) == "f")
	end)

	if launched then
		mock.quit()
	end

	os.remove(storage)
	os.remove(dir .. "/explicit")
	return passed, failed
end

return M
