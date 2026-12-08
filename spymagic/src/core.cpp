#include "core.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace spymagic
{

const char* ReportKindName(ReportKind kind)
{
    switch (kind)
    {
    case REPORT_INVALID_EVENT:
        return "invalid_event";
    case REPORT_QUEUE_OVERFLOW:
        return "queue_overflow";
    case REPORT_REJECTED:
        return "rejected";
    case REPORT_SERVER_ERROR:
        return "server_error";
    case REPORT_UNAUTHORIZED:
        return "unauthorized";
    case REPORT_STORAGE_ERROR:
        return "storage_error";
    default:
        return "unknown";
    }
}

bool IsValidUtf8(const char* s, size_t len)
{
    const unsigned char* p = (const unsigned char*)s;
    const unsigned char* end = p + len;

    while (p < end)
    {
        unsigned c = *p;

        if (c < 0x80)
        {
            ++p;
            continue;
        }

        size_t n;
        unsigned cp;

        if (c >= 0xc2 && c <= 0xdf)
        {
            n = 1;
            cp = c & 0x1f;
        }
        else if (c >= 0xe0 && c <= 0xef)
        {
            n = 2;
            cp = c & 0x0f;
        }
        else if (c >= 0xf0 && c <= 0xf4)
        {
            n = 3;
            cp = c & 0x07;
        }
        else
        {
            return false;
        }

        if ((size_t)(end - p) <= n)
            return false;

        for (size_t i = 1; i <= n; ++i)
        {
            unsigned cc = p[i];

            if ((cc & 0xc0) != 0x80)
                return false;

            cp = (cp << 6) | (cc & 0x3f);
        }

        // Overlong forms, UTF-16 surrogates and code points past U+10FFFF
        if (n == 2 && (cp < 0x800 || (cp >= 0xd800 && cp <= 0xdfff)))
            return false;

        if (n == 3 && (cp < 0x10000 || cp > 0x10ffff))
            return false;

        p += n + 1;
    }

    return true;
}

bool NormalizeUuid(const char* uuid, char out[37])
{
    if (!uuid || strlen(uuid) != 36)
        return false;

    for (int i = 0; i < 36; ++i)
    {
        char c = uuid[i];

        if (i == 8 || i == 13 || i == 18 || i == 23)
        {
            if (c != '-')
                return false;

            out[i] = c;
            continue;
        }

        if (c >= 'A' && c <= 'F')
            c = (char)(c - 'A' + 'a');

        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f')))
            return false;

        out[i] = c;
    }

    out[36] = 0;

    // The server checks the version and the variant and silently skips anything else
    if (out[14] < '1' || out[14] > '5')
        return false;

    return out[19] == '8' || out[19] == '9' || out[19] == 'a' || out[19] == 'b';
}

const char* CheckEventName(const char* name, size_t len)
{
    if (len == 0)
        return "event name is empty";

    if (len > MAX_EVENT_NAME)
        return "event name is longer than 100 bytes";

    if (!IsValidUtf8(name, len))
        return "event name is not valid UTF-8";

    for (size_t i = 0; i < len; ++i)
    {
        unsigned char c = (unsigned char)name[i];

        if (c < 0x20 || c == 0x7f)
            return "event name has control characters";
    }

    if (name[0] == ' ' || name[len - 1] == ' ')
        return "event name starts or ends with a space";

    return 0;
}

static bool IsIntegerIn(double value, double min, double max)
{
    return value >= min && value <= max && floor(value) == value;
}

// 1, 10, 100, 1000...: a problem that repeats every frame still reaches the log, but only a few times
static bool IsReportedCount(uint32_t count)
{
    while (count >= 10 && count % 10 == 0)
        count /= 10;

    return count == 1;
}

static void AppendEscaped(std::string* out, const char* s, size_t len)
{
    for (size_t i = 0; i < len; ++i)
    {
        if (s[i] == '"' || s[i] == '\\')
            out->push_back('\\');

        out->push_back(s[i]);
    }
}

// The name back from a stored event: {"sid":N,"event":"<name>",...
static std::string ExtractName(const std::string& json)
{
    static const char KEY[] = "\"event\":\"";
    size_t start = json.find(KEY);

    if (start == std::string::npos)
        return "?";

    std::string name;

    for (size_t i = start + sizeof(KEY) - 1; i < json.size(); ++i)
    {
        if (json[i] == '\\' && i + 1 < json.size())
        {
            name.push_back(json[++i]);
            continue;
        }

        if (json[i] == '"')
            break;

        name.push_back(json[i]);
    }

    return name;
}

Core::Core()
: m_QueueBytes(0)
, m_UserId(0)
, m_Platform(0)
, m_Consent(CONSENT_GRANTED)
, m_Started(false)
, m_Enabled(true)
, m_Blocked(false)
, m_Keepalive(false)
, m_NextSid(1)
, m_DrainCount(0)
, m_InFlight(false)
, m_InFlightId(0)
, m_InFlightCount(0)
, m_SentAt(0)
, m_NextRequestId(1)
, m_HasRequest(false)
, m_Failures(0)
, m_BatchAttempts(0)
, m_RetryAt(0)
, m_Dirty(false)
, m_Erase(false)
, m_SaveNow(false)
, m_LastSave(0)
, m_Now(0)
, m_LastStatus(0)
, m_Sent(0)
, m_Dropped(0)
, m_FailedRequests(0)
{
    m_Uuid[0] = 0;
    m_Request.id = 0;
    m_Request.keepalive = false;

    for (int i = 0; i < REPORT_KIND_COUNT; ++i)
        m_ReportCounts[i] = 0;
}

void Core::SetKeepalive(bool keepalive)
{
    m_Keepalive = keepalive;
}

bool Core::Start(const char* uuid, int platform, uint64_t user_id, double now, std::string* error)
{
    if (m_Started)
    {
        *error = "already started";
        return false;
    }

    char normalized[37];

    if (!NormalizeUuid(uuid, normalized))
    {
        *error = "uuid must be an RFC 4122 uuid of version 1-5";
        return false;
    }

    if (platform < 0 || platform > MAX_PLATFORM)
    {
        *error = "platform must be an integer 0-127";
        return false;
    }

    // Sent as the game gave it: the server keys devices by this string, and games already have uppercase ids
    memcpy(m_Uuid, uuid, sizeof(m_Uuid) - 1);
    m_Uuid[36] = 0;
    m_Platform = platform;
    m_UserId = user_id;
    m_Started = true;
    m_Now = now;
    m_LastSave = now;

    // Events tracked before the start had no identity yet
    for (size_t i = 0; i < m_Queue.size(); ++i)
    {
        m_Queue[i].platform = platform;
        m_Queue[i].user_id = user_id;
    }

    if (!m_Queue.empty())
        MarkDirty();

    return true;
}

bool Core::SetUser(double user_id)
{
    if (!IsIntegerIn(user_id, 0, MAX_USER_ID))
        return false;

    m_UserId = (uint64_t)user_id;
    return true;
}

bool Core::SetPlatform(double platform)
{
    if (!IsIntegerIn(platform, 0, MAX_PLATFORM))
        return false;

    m_Platform = (int)platform;
    return true;
}

void Core::SetConsent(Consent consent, double now)
{
    m_Now = now;

    if (consent == m_Consent)
        return;

    m_Consent = consent;

    if (consent == CONSENT_DENIED)
    {
        Clear();
        m_Dirty = false;
        m_Erase = true;
        m_SaveNow = true;
        return;
    }

    // Granted: what waited in memory goes out and gets saved
    if (consent == CONSENT_GRANTED && !m_Queue.empty())
    {
        m_DrainCount = (uint32_t)m_Queue.size();
        MarkDirty();
    }
}

void Core::SetEnabled(bool enabled)
{
    m_Enabled = enabled;
}

bool Core::Track(const char* name, size_t name_len, const char* detail, size_t detail_len, bool urgent, int64_t time,
                 double now, std::string* error)
{
    m_Now = now;

    if (m_Consent == CONSENT_DENIED)
    {
        *error = "no consent";
        return false;
    }

    if (!m_Enabled)
    {
        *error = "disabled";
        return false;
    }

    const char* problem = CheckEventName(name, name_len);
    bool is_name_problem = problem != 0;

    if (!problem && detail)
    {
        if (detail_len > MAX_DETAIL)
            problem = "detail is larger than 32768 bytes";
        else if (detail_len == 0 || (detail[0] != '{' && detail[0] != '['))
            problem = "detail is not a table";
        else if (!IsValidUtf8(detail, detail_len))
            problem = "detail is not valid UTF-8";
        else if (memchr(detail, '\n', detail_len))
            problem = "detail has a raw line break";
    }

    if (problem)
    {
        *error = problem;

        std::string message = problem;

        if (!is_name_problem)
        {
            message += ": ";
            message.append(name, name_len);
        }

        ReportProblem(REPORT_INVALID_EVENT, message);
        return false;
    }

    Entry entry;
    entry.user_id = m_UserId;
    entry.platform = m_Platform;
    entry.queued_at = now;
    entry.json.reserve(64 + name_len + detail_len);

    char buffer[64];
    snprintf(buffer, sizeof(buffer), "{\"sid\":%u,\"event\":\"", m_NextSid);
    entry.json += buffer;
    AppendEscaped(&entry.json, name, name_len);
    entry.json += '"';

    if (detail)
    {
        entry.json += ",\"detail\":";
        entry.json.append(detail, detail_len);
    }

    snprintf(buffer, sizeof(buffer), ",\"time\":%lld}", (long long)time);
    entry.json += buffer;

    ++m_NextSid;
    m_QueueBytes += (uint32_t)entry.json.size();
    m_Queue.push_back(entry);
    Trim();

    if (urgent)
        m_DrainCount = (uint32_t)m_Queue.size();

    MarkDirty();
    return true;
}

void Core::Flush()
{
    m_DrainCount = (uint32_t)m_Queue.size();
}

void Core::SetNextSid(uint32_t sid)
{
    if (sid > m_NextSid)
        m_NextSid = sid;
}

void Core::Pause(double now)
{
    m_Now = now;

    if (m_InFlight && now - m_SentAt >= REQUEST_TIMEOUT)
        OnResponse(m_InFlightId, 0, now);

    // The last chance before the app or the tab may be gone: no waiting for the backoff
    if (CanSend())
        StartRequest(now);

    m_SaveNow = true;
}

void Core::SaveNow()
{
    m_SaveNow = true;
}

void Core::Tick(double now)
{
    m_Now = now;

    if (m_InFlight && now - m_SentAt >= REQUEST_TIMEOUT)
        OnResponse(m_InFlightId, 0, now);

    if (CanSend() && now >= m_RetryAt && WantsSend(now))
        StartRequest(now);
}

bool Core::CanSend() const
{
    return m_Started && m_Enabled && !m_Blocked && m_Consent == CONSENT_GRANTED && !m_InFlight && !m_HasRequest &&
           !m_Queue.empty();
}

bool Core::WantsSend(double now) const
{
    if (m_DrainCount > 0)
        return true;

    if (m_Queue.size() >= MAX_BATCH_EVENTS)
        return true;

    return now - m_Queue.front().queued_at >= SEND_AGE;
}

void Core::StartRequest(double now)
{
    const Entry& first = m_Queue.front();

    std::string body;
    body.reserve(1024);

    char head[192];
    snprintf(head, sizeof(head), "{\"format\":1,\"uuid\":\"%s\",\"user_id\":%llu,\"platform\":%d,\"events\":[", m_Uuid,
             (unsigned long long)first.user_id, first.platform);
    body += head;

    uint32_t count = 0;

    for (size_t i = 0; i < m_Queue.size() && count < MAX_BATCH_EVENTS; ++i)
    {
        const Entry& entry = m_Queue[i];

        if (entry.user_id != first.user_id || entry.platform != first.platform)
            break;

        if (count > 0 && body.size() + entry.json.size() + 3 > MAX_BATCH_BYTES)
            break;

        if (count > 0)
            body += ',';

        body += entry.json;
        ++count;
    }

    body += "]}";

    m_InFlight = true;
    m_InFlightId = m_NextRequestId++;

    if (m_NextRequestId == 0)
        m_NextRequestId = 1;

    m_InFlightCount = count;
    m_SentAt = now;

    m_Request.id = m_InFlightId;
    m_Request.body.swap(body);
    m_Request.keepalive = m_Keepalive;
    m_HasRequest = true;

    // The saved queue marks a keepalive request as delivered (SPEC.md, "Closing a page")
    if (m_Keepalive)
        MarkDirty();
}

bool Core::TakeRequest(Request* out)
{
    if (!m_HasRequest)
        return false;

    out->id = m_Request.id;
    out->body.swap(m_Request.body);
    out->keepalive = m_Request.keepalive;
    m_Request.body.clear();
    m_HasRequest = false;
    return true;
}

void Core::OnResponse(uint32_t id, int status, double now)
{
    m_Now = now;

    if (!m_InFlight || id != m_InFlightId)
        return;

    uint32_t count = m_InFlightCount;

    m_LastStatus = status;
    m_InFlight = false;
    m_InFlightCount = 0;
    m_HasRequest = false;

    if (status >= 200 && status < 300)
    {
        m_Sent += count;
        RemoveHead(count);
        m_Failures = 0;
        m_BatchAttempts = 0;
        m_RetryAt = 0;
        return;
    }

    ++m_FailedRequests;

    if (m_Keepalive)
        MarkDirty();

    if (status == 401 || status == 403)
    {
        m_Blocked = true;

        char message[96];
        snprintf(message, sizeof(message), "status %d: wrong token or deleted project, sending stopped", status);
        ReportProblem(REPORT_UNAUTHORIZED, message);
        return;
    }

    bool is_transient = status == 0 || status == 408 || status == 429 || status == 503;
    bool is_server_error = status >= 500 && status < 600;

    if (!is_transient && !is_server_error)
    {
        std::string message;
        char buffer[64];
        snprintf(buffer, sizeof(buffer), "status %d, %u events dropped: ", status, count);
        message = buffer;
        message += NamesOf(0, count);

        m_Dropped += count;
        RemoveHead(count);
        m_BatchAttempts = 0;
        ReportProblem(REPORT_REJECTED, message);
        return;
    }

    if (is_server_error && !is_transient && ++m_BatchAttempts >= SERVER_ERROR_ATTEMPTS)
    {
        std::string message;
        char buffer[96];
        snprintf(buffer, sizeof(buffer), "status %d after %u attempts, %u events dropped: ", status, m_BatchAttempts,
                 count);
        message = buffer;
        message += NamesOf(0, count);

        m_Dropped += count;
        RemoveHead(count);
        m_BatchAttempts = 0;
        ReportProblem(REPORT_SERVER_ERROR, message);
    }

    ++m_Failures;

    double delay = BACKOFF_MIN;

    for (uint32_t i = 1; i < m_Failures && delay < BACKOFF_MAX; ++i)
        delay *= 2;

    m_RetryAt = now + (delay < BACKOFF_MAX ? delay : BACKOFF_MAX);
}

void Core::RemoveHead(uint32_t count)
{
    for (uint32_t i = 0; i < count && !m_Queue.empty(); ++i)
    {
        m_QueueBytes -= (uint32_t)m_Queue.front().json.size();
        m_Queue.pop_front();
    }

    m_DrainCount = m_DrainCount > count ? m_DrainCount - count : 0;
    MarkDirty();
}

// The oldest events go first, but never those in a request in flight: its answer removes them
void Core::Trim()
{
    while ((m_Queue.size() > MAX_QUEUE_EVENTS || m_QueueBytes > MAX_QUEUE_BYTES) && m_Queue.size() > m_InFlightCount)
    {
        std::deque<Entry>::iterator victim = m_Queue.begin() + m_InFlightCount;
        std::string name = ExtractName(victim->json);

        m_QueueBytes -= (uint32_t)victim->json.size();
        m_Queue.erase(victim);

        if (m_DrainCount > m_InFlightCount)
            --m_DrainCount;

        ++m_Dropped;
        ReportProblem(REPORT_QUEUE_OVERFLOW, "queue full, oldest event dropped: " + name);
    }
}

void Core::MarkDirty()
{
    if (m_Consent != CONSENT_PENDING)
        m_Dirty = true;
}

void Core::Clear()
{
    m_Queue.clear();
    m_QueueBytes = 0;
    m_DrainCount = 0;

    // The answer to a request already sent is ignored: it would remove events that are not there
    m_InFlight = false;
    m_InFlightId = 0;
    m_InFlightCount = 0;
    m_HasRequest = false;
    m_BatchAttempts = 0;
}

std::string Core::NamesOf(uint32_t from, uint32_t count) const
{
    static const uint32_t MAX_NAMES = 10;
    std::string names;

    for (uint32_t i = 0; i < count && from + i < m_Queue.size(); ++i)
    {
        if (i == MAX_NAMES)
        {
            names += ",...";
            break;
        }

        if (i > 0)
            names += ',';

        names += ExtractName(m_Queue[from + i].json);
    }

    return names;
}

bool Core::TakeSave(std::string* out, bool* erase)
{
    if (!m_Started)
        return false;

    if (m_Erase)
    {
        m_Erase = false;
        m_SaveNow = false;
        m_LastSave = m_Now;
        out->clear();
        *erase = true;
        return true;
    }

    if (!m_Dirty || m_Consent == CONSENT_PENDING)
    {
        m_SaveNow = false;
        return false;
    }

    if (!m_SaveNow && m_Now - m_LastSave < SAVE_INTERVAL)
        return false;

    m_Dirty = false;
    m_SaveNow = false;
    m_LastSave = m_Now;
    out->clear();

    // An empty queue leaves no file and, on the web, no key per page load
    if (m_Queue.empty())
    {
        *erase = true;
        return true;
    }

    *erase = false;
    out->reserve(m_QueueBytes + m_Queue.size() * 24 + 32);

    // A keepalive request outlives the page, so the next page skips its events. Not while sending fails:
    // then it most likely fails too, and the next page sends them again
    uint32_t in_flight = m_Keepalive && m_InFlight && m_Failures == 0 ? m_InFlightCount : 0;
    char buffer[64];
    snprintf(buffer, sizeof(buffer), "spymagic 1 %u\n", in_flight);
    *out += buffer;

    for (size_t i = 0; i < m_Queue.size(); ++i)
    {
        const Entry& entry = m_Queue[i];
        snprintf(buffer, sizeof(buffer), "%llu %d ", (unsigned long long)entry.user_id, entry.platform);
        *out += buffer;
        *out += entry.json;
        *out += '\n';
    }

    return true;
}

void Core::OnSaveFailed(const char* reason)
{
    m_Dirty = true;
    ReportProblem(REPORT_STORAGE_ERROR, std::string("queue not saved: ") + reason);
}

static bool ParseUnsigned(const char** p, const char* end, uint64_t* out)
{
    const char* s = *p;
    uint64_t value = 0;

    if (s >= end || *s < '0' || *s > '9')
        return false;

    while (s < end && *s >= '0' && *s <= '9')
    {
        value = value * 10 + (uint64_t)(*s - '0');

        if (value > (uint64_t)MAX_USER_ID)
            return false;

        ++s;
    }

    *p = s;
    *out = value;
    return true;
}

void Core::Load(const char* data, size_t len, double now)
{
    m_Now = now;

    if (len == 0)
        return;

    // A player who refused has nothing left on disk
    if (m_Consent == CONSENT_DENIED)
    {
        m_Erase = true;
        return;
    }

    const char* p = data;
    const char* end = data + len;
    const char* line_end = (const char*)memchr(p, '\n', len);

    static const char HEADER[] = "spymagic 1 ";
    const size_t header_len = sizeof(HEADER) - 1;

    if (!line_end || (size_t)(line_end - p) <= header_len || memcmp(p, HEADER, header_len) != 0)
    {
        ReportProblem(REPORT_STORAGE_ERROR, "saved queue has an unknown format, dropped");
        m_Erase = true;
        return;
    }

    p += header_len;
    uint64_t inflight = 0;

    if (!ParseUnsigned(&p, line_end, &inflight))
        inflight = 0;

    p = line_end + 1;

    std::deque<Entry> loaded;
    uint32_t loaded_bytes = 0;
    uint32_t broken = 0;
    uint64_t skipped = 0;

    while (p < end)
    {
        line_end = (const char*)memchr(p, '\n', (size_t)(end - p));

        if (!line_end)
            line_end = end;

        const char* s = p;
        p = line_end + 1;

        uint64_t user_id = 0;
        uint64_t platform = 0;

        if (!ParseUnsigned(&s, line_end, &user_id) || s >= line_end || *s++ != ' ' ||
            !ParseUnsigned(&s, line_end, &platform) || platform > (uint64_t)MAX_PLATFORM || s >= line_end ||
            *s++ != ' ')
        {
            ++broken;
            continue;
        }

        size_t json_len = (size_t)(line_end - s);

        if (json_len < 2 || s[0] != '{' || s[json_len - 1] != '}' || !IsValidUtf8(s, json_len))
        {
            ++broken;
            continue;
        }

        // Head events that were in a keepalive request when the page went away count as delivered
        if (skipped < inflight)
        {
            ++skipped;
            continue;
        }

        Entry entry;
        entry.user_id = user_id;
        entry.platform = (int)platform;
        entry.queued_at = now;
        entry.json.assign(s, json_len);
        loaded_bytes += (uint32_t)json_len;
        loaded.push_back(entry);
    }

    if (broken > 0)
    {
        char message[64];
        snprintf(message, sizeof(message), "%u broken lines in the saved queue skipped", broken);
        ReportProblem(REPORT_STORAGE_ERROR, message);
    }

    // Saved events are older than anything tracked in this launch, so they go first, right after a request
    // in flight
    m_Queue.insert(m_Queue.begin() + m_InFlightCount, loaded.begin(), loaded.end());
    m_QueueBytes += loaded_bytes;

    if (m_DrainCount > m_InFlightCount)
        m_DrainCount += (uint32_t)loaded.size();

    Trim();
    MarkDirty();
}

bool Core::TakeReport(Report* out)
{
    if (m_Reports.empty())
        return false;

    *out = m_Reports.front();
    m_Reports.pop_front();
    return true;
}

void Core::ReportProblem(ReportKind kind, const std::string& message)
{
    uint32_t count = ++m_ReportCounts[kind];

    if (!IsReportedCount(count))
        return;

    Report report;
    report.kind = kind;
    report.count = count;
    report.message = message;
    m_Reports.push_back(report);
}

Stats Core::GetStats(double now) const
{
    Stats stats;
    stats.queued = (uint32_t)m_Queue.size();
    stats.sent = m_Sent;
    stats.dropped = m_Dropped;
    stats.failures = m_FailedRequests;
    stats.in_flight = m_InFlight;
    stats.retry_in = m_RetryAt > now ? m_RetryAt - now : 0;
    stats.last_status = m_LastStatus;
    return stats;
}

} // namespace spymagic
