// Web only: the page script (res/web/spymagic/spymagic.js) collects events before the engine starts,
// sees the tab being hidden and keeps queues of closed tabs. web.cpp talks to it.
#ifndef SPYMAGIC_WEB_H
#define SPYMAGIC_WEB_H

#if defined(DM_PLATFORM_HTML5)

#include <stdint.h>
#include <string>

namespace spymagic
{

struct PageState
{
    std::string queue;   // events collected before the engine, in the saved queue format
    uint32_t next_sid;
    bool init_sent;      // the page already sent init (spymagic.start)
    int consent;         // set on the page, -1 if not
    int cookies;         // set on the page, -1 if not
    std::string inpoint; // location.href
    std::string referer; // document.referrer
};

struct PageCallbacks
{
    void (*on_hide)();
    void (*on_track)(const char* name, const char* detail, int urgent);
    void (*on_consent)(int consent);
    void (*on_adopt)(const char* queue);
};

// The engine takes over the page: what it collected, and from now on its calls and the tab hiding
bool PageAttach(const PageCallbacks& callbacks, PageState* state);

} // namespace spymagic

#endif

#endif
