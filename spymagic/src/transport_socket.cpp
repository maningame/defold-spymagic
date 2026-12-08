// Android, iOS and desktop: HTTPS POST on a thread of its own over the engine connection pool and TLS
// socket, the same stack http.request and extension-websocket use. One request at a time, a new
// connection each, Connection: close; only the status line of the answer is read.
#if !defined(DM_PLATFORM_HTML5)

#define DLIB_LOG_DOMAIN "SpyMagic"

#include <dmsdk/sdk.h>
#include <dmsdk/dlib/condition_variable.h>
#include <dmsdk/dlib/connection_pool.h>
#include <dmsdk/dlib/log.h>
#include <dmsdk/dlib/mutex.h>
#include <dmsdk/dlib/socket.h>
#include <dmsdk/dlib/sslsocket.h>
#include <dmsdk/dlib/thread.h>
#include <dmsdk/dlib/time.h>
#include <dmsdk/dlib/uri.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <deque>

#include "platform.h"

namespace spymagic
{

static const int CONNECT_TIMEOUT = 10 * 1000000; // us, connection and TLS handshake
static const uint64_t IO_SLICE = 500 * 1000;     // us: blocking reads and writes wake up to check for exit
static const uint64_t IO_TIMEOUT = 15 * 1000000; // us for writing the request and reading the status line

struct Job
{
    uint32_t id;
    std::string body;
};

struct Done
{
    uint32_t id;
    int status;
};

struct SocketTransport
{
    dmConnectionPool::HPool pool;
    dmThread::Thread thread;
    dmMutex::HMutex mutex;
    dmConditionVariable::HConditionVariable cond;
    std::deque<Job> jobs;
    std::deque<Done> done;
    bool quit;
    int cancel;
    bool running;
    bool ssl;
    uint16_t port;
    std::string host;
    std::string head;
};

static SocketTransport g_Transport;

static std::string HeaderValue(const std::string& value)
{
    std::string out;

    for (size_t i = 0; i < value.size(); ++i)
    {
        char c = value[i];
        out.push_back(c >= 0x20 && c < 0x7f ? c : '_');
    }

    return out;
}

static bool IsQuitting()
{
    dmMutex::Lock(g_Transport.mutex);
    bool quit = g_Transport.quit;
    dmMutex::Unlock(g_Transport.mutex);
    return quit;
}

static bool IsRetryable(dmSocket::Result result)
{
    return result == dmSocket::RESULT_WOULDBLOCK || result == dmSocket::RESULT_TRY_AGAIN ||
           result == dmSocket::RESULT_INTR;
}

static bool SendAll(dmSocket::Socket socket, dmSSLSocket::Socket ssl_socket, const std::string& data)
{
    uint64_t deadline = dmTime::GetMonotonicTime() + IO_TIMEOUT;
    const char* p = data.data();
    int left = (int)data.size();

    while (left > 0)
    {
        int sent = 0;
        dmSocket::Result result = ssl_socket ? dmSSLSocket::Send(ssl_socket, p, left, &sent)
                                             : dmSocket::Send(socket, p, left, &sent);

        if (result == dmSocket::RESULT_OK)
        {
            p += sent;
            left -= sent;
            continue;
        }

        if (!IsRetryable(result) || IsQuitting() || dmTime::GetMonotonicTime() > deadline)
            return false;

        dmTime::Sleep(1000);
    }

    return true;
}

// "HTTP/1.1 204 No Content": the status is all we need
static int ReadStatus(dmSocket::Socket socket, dmSSLSocket::Socket ssl_socket)
{
    uint64_t deadline = dmTime::GetMonotonicTime() + IO_TIMEOUT;
    char buffer[1024];
    int size = 0;

    while (size < (int)sizeof(buffer) - 1)
    {
        int received = 0;
        dmSocket::Result result = ssl_socket
                                      ? dmSSLSocket::Receive(ssl_socket, buffer + size, sizeof(buffer) - 1 - size, &received)
                                      : dmSocket::Receive(socket, buffer + size, sizeof(buffer) - 1 - size, &received);

        if (result == dmSocket::RESULT_OK)
        {
            if (received == 0)
                break;

            size += received;
            buffer[size] = 0;

            if (strstr(buffer, "\r\n"))
                break;

            continue;
        }

        if (!IsRetryable(result) || IsQuitting() || dmTime::GetMonotonicTime() > deadline)
            break;
    }

    buffer[size] = 0;
    int major = 0, minor = 0, status = 0;

    if (sscanf(buffer, "HTTP/%d.%d %d", &major, &minor, &status) != 3)
        return 0;

    return status;
}

static int Post(const std::string& body)
{
    dmConnectionPool::HConnection connection = 0;
    dmSocket::Result socket_result = dmSocket::RESULT_OK;
    dmConnectionPool::Result result =
        dmConnectionPool::Dial(g_Transport.pool, g_Transport.host.c_str(), g_Transport.port, g_Transport.ssl,
                               CONNECT_TIMEOUT, &g_Transport.cancel, &connection, &socket_result);

    if (result != dmConnectionPool::RESULT_OK)
        return 0;

    dmSocket::Socket socket = dmConnectionPool::GetSocket(g_Transport.pool, connection);
    dmSSLSocket::Socket ssl_socket = dmConnectionPool::GetSSLSocket(g_Transport.pool, connection);

    dmSocket::SetSendTimeout(socket, IO_SLICE);
    dmSocket::SetReceiveTimeout(socket, IO_SLICE);

    if (ssl_socket)
        dmSSLSocket::SetReceiveTimeout(ssl_socket, IO_SLICE);

    char length[64];
    snprintf(length, sizeof(length), "Content-Length: %u\r\n\r\n", (unsigned)body.size());

    std::string request;
    request.reserve(g_Transport.head.size() + sizeof(length) + body.size());
    request += g_Transport.head;
    request += length;
    request += body;

    int status = SendAll(socket, ssl_socket, request) ? ReadStatus(socket, ssl_socket) : 0;
    dmConnectionPool::Close(g_Transport.pool, connection);
    return status;
}

static void Worker(void* arg)
{
    (void)arg;

    for (;;)
    {
        dmMutex::Lock(g_Transport.mutex);

        while (!g_Transport.quit && g_Transport.jobs.empty())
            dmConditionVariable::Wait(g_Transport.cond, g_Transport.mutex);

        if (g_Transport.quit)
        {
            dmMutex::Unlock(g_Transport.mutex);
            break;
        }

        Job job = g_Transport.jobs.front();
        g_Transport.jobs.pop_front();
        dmMutex::Unlock(g_Transport.mutex);

        Done done;
        done.id = job.id;
        done.status = Post(job.body);

        dmMutex::Lock(g_Transport.mutex);
        g_Transport.done.push_back(done);
        dmMutex::Unlock(g_Transport.mutex);
    }
}

bool TransportInit(const Settings& settings)
{
    if (g_Transport.running)
        return true;

    dmURI::Parts parts;

    if (dmURI::Parse(settings.url.c_str(), &parts) != dmURI::RESULT_OK)
    {
        dmLogError("bad url %s", settings.url.c_str());
        return false;
    }

    g_Transport.ssl = strcmp(parts.m_Scheme, "https") == 0;

    if (!g_Transport.ssl && strcmp(parts.m_Scheme, "http") != 0)
    {
        dmLogError("url must be http or https: %s", settings.url.c_str());
        return false;
    }

    g_Transport.port = (uint16_t)(parts.m_Port > 0 ? parts.m_Port : (g_Transport.ssl ? 443 : 80));
    g_Transport.host = parts.m_Hostname;

    std::string path = parts.m_Path;

    if (path.empty() || path[0] != '/')
        path = "/" + path;

    g_Transport.head = "POST " + HeaderValue(path) + " HTTP/1.1\r\n" + "Host: " + HeaderValue(parts.m_Location) +
                       "\r\n" + "Content-Type: application/json\r\n" + "Mig-Token: " + HeaderValue(settings.token) +
                       "\r\n" + "User-Agent: " + HeaderValue(settings.user_agent) + "\r\n" + "Connection: close\r\n";

    dmConnectionPool::Params params;
    params.m_MaxConnections = 2;

    if (dmConnectionPool::New(&params, &g_Transport.pool) != dmConnectionPool::RESULT_OK)
    {
        dmLogError("can't create a connection pool");
        return false;
    }

    g_Transport.quit = false;
    g_Transport.cancel = 0;
    g_Transport.mutex = dmMutex::New();
    g_Transport.cond = dmConditionVariable::New();
    g_Transport.thread = dmThread::New(Worker, 0x80000, 0, "spymagic");
    g_Transport.running = true;
    return true;
}

void TransportSend(const Request& request)
{
    Job job;
    job.id = request.id;
    job.body = request.body;

    dmMutex::Lock(g_Transport.mutex);
    g_Transport.jobs.push_back(job);
    dmConditionVariable::Signal(g_Transport.cond);
    dmMutex::Unlock(g_Transport.mutex);
}

bool TransportPoll(uint32_t* id, int* status)
{
    dmMutex::Lock(g_Transport.mutex);
    bool found = !g_Transport.done.empty();

    if (found)
    {
        *id = g_Transport.done.front().id;
        *status = g_Transport.done.front().status;
        g_Transport.done.pop_front();
    }

    dmMutex::Unlock(g_Transport.mutex);
    return found;
}

// A request on its way is cut: the queue is already saved and sends it again next launch
void TransportFinal()
{
    if (!g_Transport.running)
        return;

    dmMutex::Lock(g_Transport.mutex);
    g_Transport.quit = true;
    g_Transport.cancel = 1;
    dmConditionVariable::Broadcast(g_Transport.cond);
    dmMutex::Unlock(g_Transport.mutex);

    dmThread::Join(g_Transport.thread);
    dmConnectionPool::Delete(g_Transport.pool);
    dmConditionVariable::Delete(g_Transport.cond);
    dmMutex::Delete(g_Transport.mutex);
    g_Transport.jobs.clear();
    g_Transport.done.clear();
    g_Transport.running = false;
}

} // namespace spymagic

#endif
