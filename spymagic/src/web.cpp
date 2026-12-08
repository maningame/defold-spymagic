// Web: requests go through fetch and the queue through localStorage of the page script
// (res/web/spymagic/spymagic.js), reached over lib/web/library_spymagic.js.
#if defined(DM_PLATFORM_HTML5)

#include <dmsdk/sdk.h>

#include <stdlib.h>
#include <string.h>
#include <deque>

#include "platform.h"
#include "web.h"

extern "C"
{
    char* SpyMagic_JS_Attach(void (*on_response)(int, int), void (*on_hide)(),
                             void (*on_track)(const char*, const char*, int), void (*on_consent)(int),
                             void (*on_adopt)(const char*));
    void SpyMagic_JS_Configure(const char* url, const char* token, int cookies);
    void SpyMagic_JS_Send(int id, const char* body, int keepalive);
    int SpyMagic_JS_Save(const char* data);
    void SpyMagic_JS_Erase();
}

namespace spymagic
{

struct Done
{
    uint32_t id;
    int status;
};

static std::deque<Done> g_Done;

static void OnResponse(int id, int status)
{
    Done done;
    done.id = (uint32_t)id;
    done.status = status;
    g_Done.push_back(done);
}

bool TransportInit(const Settings& settings)
{
    SpyMagic_JS_Configure(settings.url.c_str(), settings.token.c_str(), settings.cookies ? 1 : 0);
    return true;
}

void TransportSend(const Request& request)
{
    SpyMagic_JS_Send((int)request.id, request.body.c_str(), request.keepalive ? 1 : 0);
}

bool TransportPoll(uint32_t* id, int* status)
{
    if (g_Done.empty())
        return false;

    *id = g_Done.front().id;
    *status = g_Done.front().status;
    g_Done.pop_front();
    return true;
}

void TransportFinal()
{
}

void StorageSetPath(const char* path)
{
    (void)path;
}

// The queue of this page comes with PageAttach, queues of closed tabs with on_adopt
bool StorageLoad(std::string* data)
{
    (void)data;
    return false;
}

bool StorageSave(const std::string& data, std::string* error)
{
    if (SpyMagic_JS_Save(data.c_str()))
        return true;

    *error = "localStorage refused the queue";
    return false;
}

void StorageErase()
{
    SpyMagic_JS_Erase();
}

static const char* NextLine(const char* p, std::string* line)
{
    const char* end = strchr(p, '\n');

    if (!end)
    {
        line->assign(p);
        return p + strlen(p);
    }

    line->assign(p, (size_t)(end - p));
    return end + 1;
}

// Lines: next sid, init sent, consent, cookies, location.href, document.referrer; then the queue
bool PageAttach(const PageCallbacks& callbacks, PageState* state)
{
    char* raw = SpyMagic_JS_Attach(OnResponse, callbacks.on_hide, callbacks.on_track, callbacks.on_consent,
                                   callbacks.on_adopt);

    if (!raw)
        return false;

    std::string line;
    const char* p = raw;
    p = NextLine(p, &line);
    state->next_sid = (uint32_t)strtoul(line.c_str(), 0, 10);
    p = NextLine(p, &line);
    state->init_sent = line == "1";
    p = NextLine(p, &line);
    state->consent = atoi(line.c_str());
    p = NextLine(p, &line);
    state->cookies = atoi(line.c_str());
    p = NextLine(p, &state->inpoint);
    p = NextLine(p, &state->referer);
    state->queue.assign(p);
    free(raw);
    return true;
}

} // namespace spymagic

#endif
