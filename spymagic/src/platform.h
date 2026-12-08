// What the engine glue (spymagic.cpp) needs from a platform: sending requests and keeping the queue.
// Native platforms: transport_socket.cpp and storage_file.cpp. Web: web.cpp over the page script.
#ifndef SPYMAGIC_PLATFORM_H
#define SPYMAGIC_PLATFORM_H

#include <stdint.h>
#include <string>

#include "core.h"

namespace spymagic
{

struct Settings
{
    std::string url;
    std::string token;
    std::string user_agent;
    bool cookies;
};

// Network. Send never blocks; finished requests come back through Poll
bool TransportInit(const Settings& settings);
void TransportSend(const Request& request);
bool TransportPoll(uint32_t* id, int* status);
void TransportFinal();

// The saved queue. On native platforms the path is set by init, on the web the page picks the key
void StorageSetPath(const char* path);
bool StorageLoad(std::string* data);
bool StorageSave(const std::string& data, std::string* error);
void StorageErase();

} // namespace spymagic

#endif
