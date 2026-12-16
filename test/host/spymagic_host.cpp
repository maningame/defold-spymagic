// Host harness: runs the extension (spymagic.cpp, core.cpp, storage_file.cpp) in a plain Lua with the
// engine replaced by test/host_sdk.h and the network by a mock. Cases drive it through the `mock` module:
// launches, time, server answers, app events. Built by test/host.sh as spymagic_host.so.
#include "host_sdk.h"

#include <stdarg.h>
#include <string.h>
#include <deque>
#include <map>
#include <string>
#include <vector>

#include "../../spymagic/src/platform.h"

#if defined(SPYMAGIC_HOST_LEGACY)
extern HostExtension g_HostExtension;
#else
extern HostExtensionDecl g_HostExtensionDecl;
static HostExtension g_HostExtension;
#endif
extern "C" int lua_cjson_decode(lua_State* L, const char* json, size_t json_len, int options_index, int protected_mode,
                                char* errbuf, size_t errbuf_len);

static uint64_t g_Monotonic = 1000ull * 1000000ull;
static uint64_t g_Wall = 1765000000ull * 1000000ull;
static std::map<std::string, std::string> g_Config;
static std::vector<std::string> g_Logs;

struct Sent
{
    uint32_t id;
    std::string body;
    bool keepalive;
};

static std::vector<Sent> g_Sent;
static std::deque<std::pair<uint32_t, int> > g_Answers;
static spymagic::Settings g_Settings;
static bool g_TransportUp = false;
static int g_TransportInits = 0;
static bool g_Launched = false;
static lua_State* g_L = 0;

uint64_t HostMonotonicTime()
{
    return g_Monotonic;
}

uint64_t HostWallTime()
{
    return g_Wall;
}

const char* HostConfigString(const char* key, const char* default_value)
{
    std::map<std::string, std::string>::iterator it = g_Config.find(key);
    return it == g_Config.end() ? default_value : it->second.c_str();
}

int HostConfigInt(const char* key, int default_value)
{
    std::map<std::string, std::string>::iterator it = g_Config.find(key);
    return it == g_Config.end() ? default_value : atoi(it->second.c_str());
}

void HostLog(const char* level, const char* format, ...)
{
    char buffer[1024];
    va_list args;
    va_start(args, format);
    vsnprintf(buffer, sizeof(buffer), format, args);
    va_end(args);
    g_Logs.push_back(std::string(level) + ": " + buffer);
}

namespace spymagic
{

bool TransportInit(const Settings& settings)
{
    g_Settings = settings;
    g_TransportUp = true;
    ++g_TransportInits;
    return true;
}

void TransportSend(const Request& request)
{
    Sent sent;
    sent.id = request.id;
    sent.body = request.body;
    sent.keepalive = request.keepalive;
    g_Sent.push_back(sent);
}

bool TransportPoll(uint32_t* id, int* status)
{
    if (g_Answers.empty())
        return false;

    *id = g_Answers.front().first;
    *status = g_Answers.front().second;
    g_Answers.pop_front();
    return true;
}

void TransportFinal()
{
    g_TransportUp = false;
}

} // namespace spymagic

static dmExtension::Params Params()
{
    dmExtension::Params params;
    params.m_ConfigFile = 0;
    params.m_L = g_L;
    return params;
}

static void Advance(double seconds)
{
    g_Monotonic += (uint64_t)(seconds * 1000000.0);
    g_Wall += (uint64_t)(seconds * 1000000.0);
}

// mock.config(key, value): game.project value for the next launch, nil removes it
static int Config(lua_State* L)
{
    const char* key = luaL_checkstring(L, 1);

    if (lua_isnil(L, 2))
        g_Config.erase(key);
    else
        g_Config[key] = luaL_checkstring(L, 2);

    return 0;
}

// mock.launch(): the app starts, the spymagic module appears
static int Launch(lua_State* L)
{
    if (g_Launched)
        return luaL_error(L, "already launched");

#if !defined(SPYMAGIC_HOST_LEGACY)
    g_HostExtension = HostExtension();
    if (g_HostExtensionDecl.register_fn(&g_HostExtension) != dmExtension::RESULT_OK)
        return luaL_error(L, "register failed");
#endif
    dmExtension::AppParams app;
    app.m_ConfigFile = 0;
    g_HostExtension.app_initialize(&app);
    dmExtension::Params params = Params();
    g_HostExtension.initialize(&params);
    g_Launched = true;
    return 0;
}

// mock.quit(): the app exits
static int Quit(lua_State* L)
{
    if (!g_Launched)
        return luaL_error(L, "not launched");

    dmExtension::Params params = Params();
    g_HostExtension.finalize(&params);
    dmExtension::AppParams app;
    app.m_ConfigFile = 0;
    g_HostExtension.app_finalize(&app);
#if !defined(SPYMAGIC_HOST_LEGACY)
    if (g_HostExtensionDecl.unregister_fn)
        g_HostExtensionDecl.unregister_fn(&g_HostExtension);
#endif
    g_Launched = false;
    g_Sent.clear();
    g_Answers.clear();
    // The engine starts the next launch with a new Lua state: the module must register from scratch
    lua_pushnil(L);
    lua_setglobal(L, "spymagic");
    lua_getglobal(L, "package");
    lua_getfield(L, -1, "loaded");
    lua_pushnil(L);
    lua_setfield(L, -2, "spymagic");
    lua_pop(L, 2);
    return 0;
}

// mock.reboot(): sys.reboot, the Lua side starts over, the extension stays
static int Reboot(lua_State* L)
{
    (void)L;
    dmExtension::Params params = Params();
    g_HostExtension.finalize(&params);
    g_HostExtension.initialize(&params);
    return 0;
}

// mock.update([seconds]): time passes, then one engine frame
static int Update(lua_State* L)
{
    Advance(luaL_optnumber(L, 1, 0));
    dmExtension::Params params = Params();
    g_HostExtension.update(&params);
    return 0;
}

static int AdvanceClock(lua_State* L)
{
    Advance(luaL_checknumber(L, 1));
    return 0;
}

// mock.event("deactivate" | "activate" | "iconify" | "resize" | "started"): the engine event of 1.14.2, or what
// 1.14.1 sent for it (SPYMAGIC_HOST_LEGACY), nothing when it had none
static int Event(lua_State* L)
{
    const char* name = luaL_checkstring(L, 1);
    dmExtension::Params params = Params();

#if defined(SPYMAGIC_HOST_LEGACY)
    dmExtension::Event event;

    if (strcmp(name, "deactivate") == 0)
        event.m_Event = dmExtension::EVENT_ID_DEACTIVATEAPP;
    else if (strcmp(name, "activate") == 0)
        event.m_Event = dmExtension::EVENT_ID_ACTIVATEAPP;
    else if (strcmp(name, "iconify") == 0)
        event.m_Event = dmExtension::EVENT_ID_ICONIFYAPP;
    else if (strcmp(name, "started") == 0)
        event.m_Event = dmExtension::EVENT_ID_ENGINE_INITIALIZED;
    else if (strcmp(name, "resize") == 0)
        return 0;
    else
        return luaL_error(L, "unknown event %s", name);

    g_HostExtension.on_event(&params, &event);
#else
    if (strcmp(name, "started") == 0)
    {
        int state = 4; // ENGINE_STATE_INITIALIZED
        g_HostExtension.on_event(&params, dmEngine::EVENT_STATE, &state, sizeof(state));
        return 0;
    }

    dmEngine::WindowEvent event = dmEngine::WindowEvent();

    if (strcmp(name, "deactivate") == 0)
        event.m_Type = dmEngine::WINDOW_EVENT_FOCUS_LOST;
    else if (strcmp(name, "activate") == 0)
        event.m_Type = dmEngine::WINDOW_EVENT_FOCUS_GAINED;
    else if (strcmp(name, "iconify") == 0)
        event.m_Type = dmEngine::WINDOW_EVENT_MINIMIZED;
    else if (strcmp(name, "resize") == 0)
    {
        event.m_Type = dmEngine::WINDOW_EVENT_RESIZED;
        event.m_Data.m_Resized.m_Width = 1080;
        event.m_Data.m_Resized.m_Height = 1920;
    }
    else
        return luaL_error(L, "unknown event %s", name);

    g_HostExtension.on_event(&params, dmEngine::EVENT_WINDOW, &event, sizeof(event));
#endif
    return 0;
}

// mock.requests(): requests sent since the last call, { id, body, keepalive }
static int Requests(lua_State* L)
{
    lua_newtable(L);

    for (size_t i = 0; i < g_Sent.size(); ++i)
    {
        lua_newtable(L);
        lua_pushinteger(L, g_Sent[i].id);
        lua_setfield(L, -2, "id");
        lua_pushlstring(L, g_Sent[i].body.data(), g_Sent[i].body.size());
        lua_setfield(L, -2, "body");
        lua_pushboolean(L, g_Sent[i].keepalive);
        lua_setfield(L, -2, "keepalive");
        lua_rawseti(L, -2, (int)i + 1);
    }

    g_Sent.clear();
    return 1;
}

// mock.answer(id, status): the server answers; the extension sees it on the next frame
static int Answer(lua_State* L)
{
    g_Answers.push_back(std::make_pair((uint32_t)luaL_checkinteger(L, 1), (int)luaL_checkinteger(L, 2)));
    return 0;
}

static int GetSettings(lua_State* L)
{
    lua_newtable(L);
    lua_pushstring(L, g_Settings.url.c_str());
    lua_setfield(L, -2, "url");
    lua_pushstring(L, g_Settings.token.c_str());
    lua_setfield(L, -2, "token");
    lua_pushstring(L, g_Settings.user_agent.c_str());
    lua_setfield(L, -2, "user_agent");
    lua_pushboolean(L, g_Settings.cookies);
    lua_setfield(L, -2, "cookies");
    lua_pushboolean(L, g_TransportUp);
    lua_setfield(L, -2, "up");
    lua_pushinteger(L, g_TransportInits);
    lua_setfield(L, -2, "inits");
    return 1;
}

// mock.logs(): engine log lines since the last call
static int Logs(lua_State* L)
{
    lua_newtable(L);

    for (size_t i = 0; i < g_Logs.size(); ++i)
    {
        lua_pushstring(L, g_Logs[i].c_str());
        lua_rawseti(L, -2, (int)i + 1);
    }

    g_Logs.clear();
    return 1;
}

// mock.file(path): contents or nil
static int File(lua_State* L)
{
    FILE* file = fopen(luaL_checkstring(L, 1), "rb");

    if (!file)
    {
        lua_pushnil(L);
        return 1;
    }

    std::string data;
    char buffer[4096];
    size_t read;

    while ((read = fread(buffer, 1, sizeof(buffer), file)) > 0)
        data.append(buffer, read);

    fclose(file);
    lua_pushlstring(L, data.data(), data.size());
    return 1;
}

// mock.write(path, data): puts a saved queue in place before a launch
static int Write(lua_State* L)
{
    size_t len;
    const char* data = luaL_checklstring(L, 2, &len);
    FILE* file = fopen(luaL_checkstring(L, 1), "wb");

    if (!file)
        return luaL_error(L, "can't write");

    fwrite(data, 1, len, file);
    fclose(file);
    return 0;
}

// mock.decode(json): a request body as a table, with the engine decoder
static int Decode(lua_State* L)
{
    size_t len;
    const char* json = luaL_checklstring(L, 1, &len);
    lua_pushnil(L);
    char error[256];
    lua_cjson_decode(L, json, len, lua_gettop(L), 1, error, sizeof(error));
    return 1;
}

static int Wall(lua_State* L)
{
    lua_pushnumber(L, (lua_Number)(g_Wall / 1000000ull));
    return 1;
}

static const luaL_Reg MOCK[] = {
    {"config", Config},
    {"launch", Launch},
    {"quit", Quit},
    {"reboot", Reboot},
    {"update", Update},
    {"advance", AdvanceClock},
    {"event", Event},
    {"requests", Requests},
    {"answer", Answer},
    {"settings", GetSettings},
    {"logs", Logs},
    {"file", File},
    {"write", Write},
    {"decode", Decode},
    {"wall", Wall},
    {0, 0},
};

extern "C" int luaopen_spymagic_host(lua_State* L)
{
    g_L = L;
    luaL_register(L, "mock", MOCK);
    return 1;
}
