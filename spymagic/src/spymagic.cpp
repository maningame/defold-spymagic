// SpyMagic analytics for Defold (maningame/defold-spymagic): the spymagic Lua module over the core.
//
// The core (core.cpp) keeps the queue and decides what to send; this file feeds it engine time, runs it
// every frame from the extension update, sends and saves through the platform (platform.h) and calls the
// game listener. Requests never belong to a script, so unloading scenes loses nothing. Rules: SPEC.md.

#define EXTENSION_NAME SpyMagic
#define LIB_NAME "SpyMagic"
#define MODULE_NAME "spymagic"
#define DLIB_LOG_DOMAIN LIB_NAME

#if defined(SPYMAGIC_HOST)
#include "host_sdk.h"
#else
#include <dmsdk/sdk.h>
#include <dmsdk/dlib/log.h>
#include <dmsdk/dlib/time.h>
#if defined(DM_DECLARE_EXTENSION_3)
#include <dmsdk/engine/engine_event_gen.hpp>
#endif
#endif

#include <stdlib.h>
#include <string.h>
#include <vector>

#include "core.h"
#include "platform.h"
#include "web.h"

namespace spymagic
{

static const char* SDK_VERSION = "1.0.2";
static const char* DEFAULT_URL = "https://spymagic.pro/track/";

struct Context
{
    Core core;
    Settings settings;
    std::string version;
    std::string title;
    dmScript::LuaCallbackInfo* listener;
    // Listeners replaced while one of them runs: destroyed once it returns
    std::vector<dmScript::LuaCallbackInfo*> retired;
    bool dispatching;
    bool transport_ready;

    Context() : listener(0), dispatching(false), transport_ready(false) {}
};

static Context* g_Context = 0;

static double Now()
{
    return (double)dmTime::GetMonotonicTime() / 1000000.0;
}

static int64_t WallTime()
{
    return (int64_t)(dmTime::GetTime() / 1000000);
}

// Answers in, requests and saves out. pause: the app or the tab is going away
static void Pump(bool pause)
{
    Context* c = g_Context;
    double now = Now();
    uint32_t id;
    int status;

    if (c->transport_ready)
    {
        while (TransportPoll(&id, &status))
            c->core.OnResponse(id, status, now);
    }

    if (pause)
        c->core.Pause(now);
    else
        c->core.Tick(now);

    Request request;

    if (c->core.TakeRequest(&request))
    {
        if (c->transport_ready)
            TransportSend(request);
        else
            c->core.OnResponse(request.id, 0, now);
    }

    std::string data;
    bool erase = false;

    if (c->core.TakeSave(&data, &erase))
    {
        if (erase)
        {
            StorageErase();
        }
        else
        {
            std::string error;

            if (!StorageSave(data, &error))
                c->core.OnSaveFailed(error.c_str());
        }
    }
}

static void DispatchReports()
{
    Context* c = g_Context;
    Report report;

    while (c->core.TakeReport(&report))
    {
        dmLogWarning("%s (%u): %s", ReportKindName(report.kind), report.count, report.message.c_str());

        dmScript::LuaCallbackInfo* listener = c->listener;

        if (!listener || !dmScript::IsCallbackValid(listener))
            continue;

        lua_State* L = dmScript::GetCallbackLuaContext(listener);
        DM_LUA_STACK_CHECK(L, 0);

        if (!dmScript::SetupCallback(listener))
            continue;

        lua_pushstring(L, ReportKindName(report.kind));
        lua_newtable(L);
        lua_pushinteger(L, (lua_Integer)report.count);
        lua_setfield(L, -2, "count");
        lua_pushlstring(L, report.message.data(), report.message.size());
        lua_setfield(L, -2, "message");

        // The listener may replace itself: it stays alive until the call is over
        c->dispatching = true;
        dmScript::PCall(L, 3, 0);
        c->dispatching = false;
        dmScript::TeardownCallback(listener);

        for (size_t i = 0; i < c->retired.size(); ++i)
            dmScript::DestroyCallback(c->retired[i]);

        c->retired.clear();
    }
}

static int Fail(lua_State* L, const char* error)
{
    lua_pushboolean(L, 0);
    lua_pushstring(L, error);
    return 2;
}

static int Result(lua_State* L, bool ok, const std::string& error)
{
    if (ok)
    {
        lua_pushboolean(L, 1);
        return 1;
    }

    return Fail(L, error.c_str());
}

// The engine encoder raises a Lua error on NaN, infinity, sparse arrays and cycles: run it protected
static int EncodeProtected(lua_State* L)
{
    char* json = 0;
    size_t len = 0;

    // Index 2 is nil: default encoder options
    dmScript::LuaToJson(L, 1, 2, &json, &len);
    lua_pushlstring(L, json ? json : "", len);
    free(json);
    return 1;
}

static bool EncodeDetail(lua_State* L, int index, std::string* json, std::string* error)
{
    lua_pushcfunction(L, EncodeProtected);
    lua_pushvalue(L, index);
    lua_pushnil(L);

    if (lua_pcall(L, 2, 1, 0) != 0)
    {
        const char* message = lua_tostring(L, -1);
        *error = std::string("detail can't be encoded: ") + (message ? message : "?");
        lua_pop(L, 1);
        return false;
    }

    size_t len = 0;
    const char* s = lua_tolstring(L, -1, &len);
    json->assign(s, len);
    lua_pop(L, 1);
    return true;
}

// detail_index: a table on the stack or 0
static int TrackEvent(lua_State* L, const char* name, size_t name_len, int detail_index, bool urgent)
{
    Context* c = g_Context;
    std::string json;
    std::string error;

    if (detail_index && !EncodeDetail(L, detail_index, &json, &error))
    {
        std::string message = error;

        if (!CheckEventName(name, name_len))
        {
            message += ": ";
            message.append(name, name_len);
        }

        c->core.ReportProblem(REPORT_INVALID_EVENT, message);
        return Fail(L, error.c_str());
    }

    bool ok = c->core.Track(name, name_len, detail_index ? json.data() : 0, json.size(), urgent, WallTime(), Now(),
                            &error);
    return Result(L, ok, error);
}

// A copy of the detail table (or a new one) with user_id: the server's cron reads it from there
static int PushDetailWithUser(lua_State* L, int detail_index, double user_id)
{
    lua_newtable(L);
    int copy = lua_gettop(L);

    if (detail_index)
    {
        lua_pushnil(L);

        while (lua_next(L, detail_index) != 0)
        {
            lua_pushvalue(L, -2);
            lua_insert(L, -2);
            lua_settable(L, copy);
        }
    }

    lua_pushnumber(L, user_id);
    lua_setfield(L, copy, "user_id");
    return copy;
}

static int OptionalTable(lua_State* L, int index, const char* what, const char** error)
{
    if (lua_isnoneornil(L, index))
        return 0;

    if (!lua_istable(L, index))
    {
        *error = what;
        return 0;
    }

    return index;
}

static int Track(lua_State* L)
{
    if (lua_type(L, 1) != LUA_TSTRING)
        return Fail(L, "event name must be a string");

    const char* error = 0;
    int detail = OptionalTable(L, 2, "detail must be a table", &error);

    if (error)
        return Fail(L, error);

    size_t name_len = 0;
    const char* name = lua_tolstring(L, 1, &name_len);
    return TrackEvent(L, name, name_len, detail, lua_toboolean(L, 3) != 0);
}

static int Identify(lua_State* L, const char* event)
{
    Context* c = g_Context;
    double user_id = lua_type(L, 1) == LUA_TNUMBER ? lua_tonumber(L, 1) : -1;
    const char* error = 0;
    int detail = OptionalTable(L, 2, "detail must be a table", &error);

    if (error)
        return Fail(L, error);

    if (user_id < 1 || !c->core.SetUser(user_id))
        return Fail(L, "user id must be a positive integer");

    int copy = PushDetailWithUser(L, detail, user_id);
    int results = TrackEvent(L, event, strlen(event), copy, true);
    lua_remove(L, copy);
    return results;
}

static int Register(lua_State* L)
{
    return Identify(L, "register");
}

static int Auth(lua_State* L)
{
    return Identify(L, "auth");
}

static int SetUser(lua_State* L)
{
    double user_id = lua_type(L, 1) == LUA_TNUMBER ? lua_tonumber(L, 1) : -1;

    if (!g_Context->core.SetUser(user_id))
        return Fail(L, "user id must be an integer 0 to 2^53");

    lua_pushboolean(L, 1);
    return 1;
}

static int SetPlatform(lua_State* L)
{
    double platform = lua_type(L, 1) == LUA_TNUMBER ? lua_tonumber(L, 1) : -1;

    if (!g_Context->core.SetPlatform(platform))
        return Fail(L, "platform must be an integer 0-127");

    lua_pushboolean(L, 1);
    return 1;
}

static bool ToConsent(lua_State* L, int index, Consent* out)
{
    if (lua_type(L, index) != LUA_TNUMBER)
        return false;

    lua_Number value = lua_tonumber(L, index);

    if (value != CONSENT_PENDING && value != CONSENT_GRANTED && value != CONSENT_DENIED)
        return false;

    *out = (Consent)(int)value;
    return true;
}

static int SetConsent(lua_State* L)
{
    Consent consent;

    if (!ToConsent(L, 1, &consent))
        return Fail(L, "consent must be spymagic.CONSENT_PENDING, CONSENT_GRANTED or CONSENT_DENIED");

    g_Context->core.SetConsent(consent, Now());
    lua_pushboolean(L, 1);
    return 1;
}

static int SetEnabled(lua_State* L)
{
    g_Context->core.SetEnabled(lua_toboolean(L, 1) != 0);
    return 0;
}

static int Flush(lua_State* L)
{
    (void)L;
    g_Context->core.Flush();
    Pump(false);
    return 0;
}

static int SetListener(lua_State* L)
{
    Context* c = g_Context;

    if (c->listener)
    {
        if (c->dispatching)
            c->retired.push_back(c->listener);
        else
            dmScript::DestroyCallback(c->listener);

        c->listener = 0;
    }

    if (lua_isfunction(L, 1))
        c->listener = dmScript::CreateCallback(L, 1);

    return 0;
}

static int GetStats(lua_State* L)
{
    Stats stats = g_Context->core.GetStats(Now());

    lua_newtable(L);
    lua_pushinteger(L, (lua_Integer)stats.queued);
    lua_setfield(L, -2, "queued");
    lua_pushinteger(L, (lua_Integer)stats.sent);
    lua_setfield(L, -2, "sent");
    lua_pushinteger(L, (lua_Integer)stats.dropped);
    lua_setfield(L, -2, "dropped");
    lua_pushinteger(L, (lua_Integer)stats.failures);
    lua_setfield(L, -2, "failures");
    lua_pushboolean(L, stats.in_flight);
    lua_setfield(L, -2, "in_flight");
    lua_pushnumber(L, stats.retry_in);
    lua_setfield(L, -2, "retry_in");
    lua_pushinteger(L, stats.last_status);
    lua_setfield(L, -2, "last_status");
    lua_pushboolean(L, g_Context->core.IsStarted());
    lua_setfield(L, -2, "started");
    return 1;
}

static const char* StringField(lua_State* L, int table, const char* key, bool* bad)
{
    lua_getfield(L, table, key);
    const char* value = 0;

    if (lua_type(L, -1) == LUA_TSTRING)
        value = lua_tostring(L, -1);
    else if (!lua_isnil(L, -1))
        *bad = true;

    lua_pop(L, 1);
    return value; // stays alive: the string is referenced by the options table
}

static bool NumberField(lua_State* L, int table, const char* key, double* out, bool* bad)
{
    lua_getfield(L, table, key);
    bool found = false;

    if (lua_type(L, -1) == LUA_TNUMBER)
    {
        *out = lua_tonumber(L, -1);
        found = true;
    }
    else if (!lua_isnil(L, -1))
    {
        *bad = true;
    }

    lua_pop(L, 1);
    return found;
}

#if !defined(DM_PLATFORM_HTML5)
// sys.get_save_file(<project title>, "spymagic"): the folder the game saves go to
static std::string DefaultStoragePath(lua_State* L)
{
    std::string path;
    lua_getglobal(L, "sys");

    if (lua_istable(L, -1))
    {
        lua_getfield(L, -1, "get_save_file");
        lua_pushstring(L, g_Context->title.c_str());
        lua_pushstring(L, "spymagic");

        if (lua_pcall(L, 2, 1, 0) == 0 && lua_type(L, -1) == LUA_TSTRING)
            path = lua_tostring(L, -1);

        lua_pop(L, 1);
    }

    lua_pop(L, 1);
    return path;
}
#endif

#if defined(DM_PLATFORM_HTML5)
static PageState g_Page;

static void OnPageHide()
{
    if (g_Context)
        Pump(true);
}

static void OnPageTrack(const char* name, const char* detail, int urgent)
{
    if (!g_Context)
        return;

    std::string error;
    g_Context->core.Track(name, strlen(name), detail, detail ? strlen(detail) : 0, urgent != 0, WallTime(), Now(),
                          &error);
}

static void OnPageConsent(int consent)
{
    if (g_Context && consent >= CONSENT_PENDING && consent <= CONSENT_DENIED)
        g_Context->core.SetConsent((Consent)consent, Now());
}

static void OnPageAdopt(const char* queue)
{
    if (g_Context && queue)
        g_Context->core.Load(queue, strlen(queue), Now());
}
#endif

// spymagic.init({ uuid, platform, user_id, consent, detail, send_init, url, token, cookies, storage })
static int Init(lua_State* L)
{
    Context* c = g_Context;

    if (!lua_istable(L, 1))
        return Fail(L, "options must be a table");

    bool bad = false;
    const char* uuid = StringField(L, 1, "uuid", &bad);
    const char* url = StringField(L, 1, "url", &bad);
    const char* token = StringField(L, 1, "token", &bad);
    const char* storage = StringField(L, 1, "storage", &bad);
    double platform = 0;
    double user_id = 0;
    NumberField(L, 1, "platform", &platform, &bad);
    NumberField(L, 1, "user_id", &user_id, &bad);

    if (bad)
        return Fail(L, "uuid, url, token and storage must be strings, platform and user_id numbers");

    Consent consent = c->core.GetConsent();
    bool has_consent = false;
    lua_getfield(L, 1, "consent");

    if (!lua_isnil(L, -1))
    {
        if (!ToConsent(L, -1, &consent))
        {
            lua_pop(L, 1);
            return Fail(L, "consent must be spymagic.CONSENT_PENDING, CONSENT_GRANTED or CONSENT_DENIED");
        }

        has_consent = true;
    }

    lua_pop(L, 1);

    lua_getfield(L, 1, "cookies");
    int cookies = lua_isnil(L, -1) ? -1 : (lua_toboolean(L, -1) ? 1 : 0);
    lua_pop(L, 1);

    // false: the game sends init itself once it knows everything the server keeps from it (the platform)
    lua_getfield(L, 1, "send_init");
    bool send_init = lua_isnil(L, -1) || lua_toboolean(L, -1);
    lua_pop(L, 1);

    lua_getfield(L, 1, "detail");
    int detail = lua_istable(L, -1) ? lua_gettop(L) : 0;

    if (!detail && !lua_isnil(L, -1))
    {
        lua_pop(L, 1);
        return Fail(L, "detail must be a table");
    }

    // Again after sys.reboot: the same player goes on, init is not sent twice
    if (c->core.IsStarted())
    {
        char normalized[37];
        char started[37];

        if (!uuid || !NormalizeUuid(uuid, normalized) || !NormalizeUuid(c->core.GetUuid(), started) ||
            strcmp(normalized, started) != 0)
        {
            lua_pop(L, 1);
            return Fail(L, "already started with another uuid");
        }

        c->core.SetPlatform(platform);
        c->core.SetUser(user_id);

        if (has_consent)
            c->core.SetConsent(consent, Now());

        lua_pop(L, 1);
        lua_pushboolean(L, 1);
        return 1;
    }

    if (url)
        c->settings.url = url;

    if (token)
        c->settings.token = token;

    double now = Now();
    bool init_sent = false;

#if defined(DM_PLATFORM_HTML5)
    PageCallbacks callbacks;
    callbacks.on_hide = OnPageHide;
    callbacks.on_track = OnPageTrack;
    callbacks.on_consent = OnPageConsent;
    callbacks.on_adopt = OnPageAdopt;
    bool attached = PageAttach(callbacks, &g_Page);

    if (attached)
    {
        if (!has_consent && g_Page.consent >= 0)
            consent = (Consent)g_Page.consent;

        if (cookies < 0 && g_Page.cookies >= 0)
            cookies = g_Page.cookies;

        init_sent = g_Page.init_sent;
        c->core.SetNextSid(g_Page.next_sid);
    }
#endif

    if (cookies >= 0)
        c->settings.cookies = cookies != 0;

    if (!c->core.SetPlatform(platform) || !c->core.SetUser(user_id))
    {
        lua_pop(L, 1);
        return Fail(L, "platform must be an integer 0-127, user_id an integer 0 to 2^53");
    }

    c->core.SetConsent(consent, now);
    std::string error;

    if (!c->core.Start(uuid, c->core.GetPlatform(), c->core.GetUser(), now, &error))
    {
        lua_pop(L, 1);
        return Fail(L, error.c_str());
    }

    c->transport_ready = TransportInit(c->settings);

    if (!c->transport_ready)
        dmLogError("can't send to %s", c->settings.url.c_str());

#if defined(DM_PLATFORM_HTML5)
    if (attached)
        c->core.Load(g_Page.queue.data(), g_Page.queue.size(), now);
#else
    std::string path = storage ? std::string(storage) : DefaultStoragePath(L);
    StorageSetPath(path.c_str());
    std::string saved;

    if (!path.empty() && StorageLoad(&saved))
        c->core.Load(saved.data(), saved.size(), now);
#endif
    (void)storage;

    if (send_init && !init_sent)
    {
        // init: SDK fields first, the game's detail may override them
        lua_newtable(L);
        int init_detail = lua_gettop(L);
        lua_pushstring(L, c->version.c_str());
        lua_setfield(L, init_detail, "version");
#if defined(DM_PLATFORM_HTML5)
        if (attached)
        {
            lua_pushstring(L, g_Page.inpoint.c_str());
            lua_setfield(L, init_detail, "inpoint");
            lua_pushstring(L, g_Page.referer.c_str());
            lua_setfield(L, init_detail, "referer");
        }
#endif
        if (detail)
        {
            lua_pushnil(L);

            while (lua_next(L, detail) != 0)
            {
                lua_pushvalue(L, -2);
                lua_insert(L, -2);
                lua_settable(L, init_detail);
            }
        }

        int results = TrackEvent(L, "init", 4, init_detail, true);
        lua_pop(L, results);
        lua_pop(L, 1);
    }

    lua_pop(L, 1);
    Pump(false);
    lua_pushboolean(L, 1);
    return 1;
}

static const luaL_Reg Module_methods[] = {
    {"init", Init},
    {"track", Track},
    {"register", Register},
    {"auth", Auth},
    {"set_user", SetUser},
    {"set_platform", SetPlatform},
    {"set_consent", SetConsent},
    {"set_enabled", SetEnabled},
    {"flush", Flush},
    {"set_listener", SetListener},
    {"get_stats", GetStats},
    {0, 0},
};

static void LuaInit(lua_State* L)
{
    DM_LUA_STACK_CHECK(L, 0);
    luaL_register(L, MODULE_NAME, Module_methods);

    lua_pushinteger(L, CONSENT_PENDING);
    lua_setfield(L, -2, "CONSENT_PENDING");
    lua_pushinteger(L, CONSENT_GRANTED);
    lua_setfield(L, -2, "CONSENT_GRANTED");
    lua_pushinteger(L, CONSENT_DENIED);
    lua_setfield(L, -2, "CONSENT_DENIED");
    lua_pushstring(L, SDK_VERSION);
    lua_setfield(L, -2, "VERSION");

    lua_pop(L, 1);
}

// Header values must be printable ASCII: anything else in the project title becomes '_'
static std::string AsciiOnly(const char* s)
{
    std::string out;

    for (; *s; ++s)
        out.push_back(*s >= 0x20 && *s < 0x7f ? *s : '_');

    return out;
}

static const char* PlatformName()
{
#if defined(DM_PLATFORM_ANDROID)
    return "Android";
#elif defined(DM_PLATFORM_IOS)
    return "iOS";
#elif defined(DM_PLATFORM_WINDOWS)
    return "Windows";
#elif defined(DM_PLATFORM_OSX)
    return "macOS";
#elif defined(DM_PLATFORM_LINUX)
    return "Linux";
#elif defined(DM_PLATFORM_HTML5)
    return "HTML5";
#else
    return "unknown";
#endif
}

} // namespace spymagic

static dmExtension::Result AppInitializeSpyMagic(dmExtension::AppParams* params)
{
    using namespace spymagic;
    g_Context = new Context();

    dmConfigFile::HConfig config = params->m_ConfigFile;
    g_Context->settings.url = dmConfigFile::GetString(config, "spymagic.url", DEFAULT_URL);
    g_Context->settings.token = dmConfigFile::GetString(config, "spymagic.token", "");
    g_Context->settings.cookies = dmConfigFile::GetInt(config, "spymagic.cookies", 1) != 0;
    g_Context->version = dmConfigFile::GetString(config, "project.version", "");
    g_Context->title = dmConfigFile::GetString(config, "project.title", "defold");

    // <game>/<version> SpyMagic/<sdk> (<platform>): the server stores it for logins
    g_Context->settings.user_agent = AsciiOnly(g_Context->title.c_str()) + "/" + AsciiOnly(g_Context->version.c_str()) +
                                     " SpyMagic/" + SDK_VERSION + " (" + PlatformName() + ")";

#if defined(DM_PLATFORM_HTML5)
    g_Context->core.SetKeepalive(true);
#endif

    if (g_Context->settings.token.empty())
        dmLogWarning("spymagic.token is empty in game.project: events will not be accepted");

    return dmExtension::RESULT_OK;
}

static dmExtension::Result InitializeSpyMagic(dmExtension::Params* params)
{
    spymagic::LuaInit(params->m_L);
    return dmExtension::RESULT_OK;
}

static dmExtension::Result UpdateSpyMagic(dmExtension::Params* params)
{
    (void)params;
    spymagic::Pump(false);
    spymagic::DispatchReports();
    return dmExtension::RESULT_OK;
}

// Defold 1.14.2 declares extensions through a register callback and sends one generic engine event; 1.14.1 has
// neither, and 1.14.2 warns about its legacy event callback. DM_DECLARE_EXTENSION_3 tells them apart.
#if defined(DM_DECLARE_EXTENSION_3)
#define SPYMAGIC_ENGINE_EVENTS 1
#endif

#if defined(SPYMAGIC_ENGINE_EVENTS)
// Backgrounded apps may be killed without another frame: send and save now. Focus lost and minimized are what
// 1.14.1 called DEACTIVATEAPP and ICONIFYAPP.
static void OnEventSpyMagic(dmExtension::Params* params, dmhash_t event_id, const void* data, uint32_t data_size)
{
    (void)params;

    if (event_id != dmEngine::EVENT_WINDOW || !data || data_size != sizeof(dmEngine::WindowEvent))
        return;

    dmEngine::WindowEventType type = ((const dmEngine::WindowEvent*)data)->m_Type;
    if (type == dmEngine::WINDOW_EVENT_FOCUS_LOST || type == dmEngine::WINDOW_EVENT_MINIMIZED)
        spymagic::Pump(true);
}
#else
static void OnEventSpyMagic(dmExtension::Params* params, const dmExtension::Event* event)
{
    (void)params;

    // Backgrounded apps may be killed without another frame: send and save now
    if (event->m_Event == dmExtension::EVENT_ID_ICONIFYAPP || event->m_Event == dmExtension::EVENT_ID_DEACTIVATEAPP)
        spymagic::Pump(true);
}
#endif

// Also on sys.reboot: the Lua state goes away with the listener, the queue stays
static dmExtension::Result FinalizeSpyMagic(dmExtension::Params* params)
{
    (void)params;
    spymagic::Context* c = spymagic::g_Context;

    if (c->listener)
    {
        dmScript::DestroyCallback(c->listener);
        c->listener = 0;
    }

    c->core.SaveNow();
    spymagic::Pump(false);
    return dmExtension::RESULT_OK;
}

static dmExtension::Result AppFinalizeSpyMagic(dmExtension::AppParams* params)
{
    (void)params;
    spymagic::Context* c = spymagic::g_Context;

    if (c->transport_ready)
        spymagic::TransportFinal();

    delete c;
    spymagic::g_Context = 0;
    return dmExtension::RESULT_OK;
}

#if defined(SPYMAGIC_ENGINE_EVENTS)
// Runs before AppInitialize on every engine start, sys.reboot included
static dmExtension::Result RegisterSpyMagic(dmExtension::HExtension extension)
{
    dmExtension::SetAppInitializeFn(extension, AppInitializeSpyMagic);
    dmExtension::SetAppFinalizeFn(extension, AppFinalizeSpyMagic);
    dmExtension::SetInitializeFn(extension, InitializeSpyMagic);
    dmExtension::SetFinalizeFn(extension, FinalizeSpyMagic);
    dmExtension::SetUpdateFn(extension, UpdateSpyMagic);
    dmExtension::SetEventFn(extension, OnEventSpyMagic);
    return dmExtension::RESULT_OK;
}

DM_DECLARE_EXTENSION(EXTENSION_NAME, RegisterSpyMagic, 0)
#else
DM_DECLARE_EXTENSION(EXTENSION_NAME, LIB_NAME, AppInitializeSpyMagic, AppFinalizeSpyMagic, InitializeSpyMagic,
                     UpdateSpyMagic, OnEventSpyMagic, FinalizeSpyMagic)
#endif
