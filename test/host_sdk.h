// dmsdk stand-in for host tests (test/host.sh): Lua from the host, the engine's JSON encoder (lua_cjson.c of
// Defold 1.14.1, fetched by host.sh; 1.14.2 has its own with the same refusals), a clock, game.project and the
// extension lifecycle driven by the test harness (test/host/spymagic_host.cpp).
#ifndef SPYMAGIC_HOST_SDK_H
#define SPYMAGIC_HOST_SDK_H

#include <lua.hpp>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

// Provided by the harness
uint64_t HostMonotonicTime();
uint64_t HostWallTime();
const char* HostConfigString(const char* key, const char* default_value);
int HostConfigInt(const char* key, int default_value);
void HostLog(const char* level, const char* format, ...) __attribute__((format(printf, 2, 3)));

extern "C" int lua_cjson_encode(lua_State* L, int index, int options_index, char** json, size_t* json_length);

#define dmLogWarning(...) HostLog("WARNING", __VA_ARGS__)
#define dmLogError(...) HostLog("ERROR", __VA_ARGS__)
#define dmLogInfo(...) HostLog("INFO", __VA_ARGS__)

namespace dmTime
{
inline uint64_t GetMonotonicTime()
{
    return HostMonotonicTime();
}

inline uint64_t GetTime()
{
    return HostWallTime();
}
} // namespace dmTime

namespace dmConfigFile
{
typedef void* HConfig;

inline const char* GetString(HConfig, const char* key, const char* default_value)
{
    return HostConfigString(key, default_value);
}

inline int32_t GetInt(HConfig, const char* key, int32_t default_value)
{
    return HostConfigInt(key, default_value);
}
} // namespace dmConfigFile

namespace dmSys
{
enum Result
{
    RESULT_OK = 0,
    RESULT_UNKNOWN = -1000,
};

inline Result Rename(const char* dst, const char* src)
{
    return rename(src, dst) == 0 ? RESULT_OK : RESULT_UNKNOWN;
}

inline Result Unlink(const char* path)
{
    return unlink(path) == 0 ? RESULT_OK : RESULT_UNKNOWN;
}
} // namespace dmSys

struct HostStackCheck
{
    lua_State* m_L;
    int m_Expected;

    HostStackCheck(lua_State* L, int diff) : m_L(L), m_Expected(lua_gettop(L) + diff) {}

    ~HostStackCheck()
    {
        if (lua_gettop(m_L) != m_Expected)
        {
            fprintf(stderr, "Lua stack is %d, expected %d\n", lua_gettop(m_L), m_Expected);
            abort();
        }
    }
};

#define DM_LUA_STACK_CHECK(L, diff) HostStackCheck host_stack_check(L, diff)

namespace dmScript
{
// The engine calls listeners with the script instance as self; the host has none and passes nil
struct LuaCallbackInfo
{
    lua_State* m_L;
    int m_Function;
};

inline LuaCallbackInfo* CreateCallback(lua_State* L, int index)
{
    LuaCallbackInfo* callback = new LuaCallbackInfo();
    callback->m_L = L;
    lua_pushvalue(L, index);
    callback->m_Function = luaL_ref(L, LUA_REGISTRYINDEX);
    return callback;
}

inline bool IsCallbackValid(LuaCallbackInfo* callback)
{
    return callback && callback->m_Function != LUA_NOREF;
}

inline void DestroyCallback(LuaCallbackInfo* callback)
{
    luaL_unref(callback->m_L, LUA_REGISTRYINDEX, callback->m_Function);
    delete callback;
}

inline lua_State* GetCallbackLuaContext(LuaCallbackInfo* callback)
{
    return callback->m_L;
}

inline bool SetupCallback(LuaCallbackInfo* callback)
{
    lua_rawgeti(callback->m_L, LUA_REGISTRYINDEX, callback->m_Function);
    lua_pushnil(callback->m_L);
    return true;
}

// Reads the callback, so ASan catches a teardown of one destroyed during the call
inline void TeardownCallback(LuaCallbackInfo* callback)
{
    volatile int function = callback->m_Function;
    (void)function;
}

inline int PCall(lua_State* L, int nargs, int nresults)
{
    int result = lua_pcall(L, nargs, nresults, 0);

    if (result != 0)
    {
        HostLog("ERROR", "listener failed: %s", lua_tostring(L, -1));
        lua_pop(L, 1);
    }

    return result;
}

inline int LuaToJson(lua_State* L, int index, int options_index, char** json, size_t* json_length)
{
    return lua_cjson_encode(L, index, options_index, json, json_length);
}
} // namespace dmScript

namespace dmExtension
{
enum Result
{
    RESULT_OK = 0,
};

struct AppParams
{
    dmConfigFile::HConfig m_ConfigFile;
};

struct Params
{
    dmConfigFile::HConfig m_ConfigFile;
    lua_State* m_L;
};
} // namespace dmExtension

// Defold 1.14.2 by default; SPYMAGIC_HOST_LEGACY stands for 1.14.1, without the register callback and generic events
#if defined(SPYMAGIC_HOST_LEGACY)

namespace dmExtension
{
enum EventID
{
    EVENT_ID_ACTIVATEAPP,
    EVENT_ID_DEACTIVATEAPP,
    EVENT_ID_ICONIFYAPP,
    EVENT_ID_DEICONIFYAPP,
    EVENT_ID_ENGINE_INITIALIZED,
    EVENT_ID_ENGINE_DELETE,
};

struct Event
{
    EventID m_Event;
};
} // namespace dmExtension

struct HostExtension
{
    dmExtension::Result (*app_initialize)(dmExtension::AppParams*);
    dmExtension::Result (*app_finalize)(dmExtension::AppParams*);
    dmExtension::Result (*initialize)(dmExtension::Params*);
    dmExtension::Result (*update)(dmExtension::Params*);
    void (*on_event)(dmExtension::Params*, const dmExtension::Event*);
    dmExtension::Result (*finalize)(dmExtension::Params*);
};

// The harness drives the extension through these instead of the engine
#define DM_DECLARE_EXTENSION(symbol, name, app_init, app_final, init, update, on_event, final)                        \
    HostExtension g_HostExtension = {app_init, app_final, init, update, on_event, final};

#else

typedef uint64_t dmhash_t;

// dmsdk/engine/engine_event.h: the window events, hashes as in the engine
namespace dmEngine
{
static const dmhash_t EVENT_STATE = 0xd92614b3c5b3e228ULL;
static const dmhash_t EVENT_WINDOW = 0xb21cd20030d03b2fULL;

enum WindowEventType
{
    WINDOW_EVENT_RESIZED = 0,
    WINDOW_EVENT_MINIMIZED = 1,
    WINDOW_EVENT_RESTORED = 2,
    WINDOW_EVENT_FOCUS_GAINED = 3,
    WINDOW_EVENT_FOCUS_LOST = 4,
};

struct WindowEvent
{
    void* m_Window;
    WindowEventType m_Type;
    union
    {
        struct
        {
            uint32_t m_Width;
            uint32_t m_Height;
        } m_Resized;
    } m_Data;
};
} // namespace dmEngine

struct HostExtension
{
    dmExtension::Result (*app_initialize)(dmExtension::AppParams*);
    dmExtension::Result (*app_finalize)(dmExtension::AppParams*);
    dmExtension::Result (*initialize)(dmExtension::Params*);
    dmExtension::Result (*update)(dmExtension::Params*);
    void (*on_event)(dmExtension::Params*, dmhash_t, const void*, uint32_t);
    dmExtension::Result (*finalize)(dmExtension::Params*);
};

namespace dmExtension
{
typedef HostExtension* HExtension;

inline void SetAppInitializeFn(HExtension e, Result (*fn)(AppParams*)) { e->app_initialize = fn; }
inline void SetAppFinalizeFn(HExtension e, Result (*fn)(AppParams*)) { e->app_finalize = fn; }
inline void SetInitializeFn(HExtension e, Result (*fn)(Params*)) { e->initialize = fn; }
inline void SetFinalizeFn(HExtension e, Result (*fn)(Params*)) { e->finalize = fn; }
inline void SetUpdateFn(HExtension e, Result (*fn)(Params*)) { e->update = fn; }
inline void SetEventFn(HExtension e, void (*fn)(Params*, dmhash_t, const void*, uint32_t)) { e->on_event = fn; }
} // namespace dmExtension

struct HostExtensionDecl
{
    dmExtension::Result (*register_fn)(dmExtension::HExtension);
    dmExtension::Result (*unregister_fn)(dmExtension::HExtension);
};

// The harness registers the extension on every launch, as the engine does, and drives it through g_HostExtension
#define DM_DECLARE_EXTENSION_3(name, register_fn, unregister_fn) HostExtensionDecl g_HostExtensionDecl = {register_fn, unregister_fn};
#define DM_DECLARE_EXTENSION(name, register_fn, unregister_fn) DM_DECLARE_EXTENSION_3(name, register_fn, unregister_fn)

#endif

#endif
