// SpyMagic core: event queue, batches, retries, consent and the saved queue. Plain C++, no engine
// headers, so the host tests build it as is. It does no I/O itself: the platform layer feeds it time and
// answers and takes requests, file writes and reports out of it (SPEC.md).
#ifndef SPYMAGIC_CORE_H
#define SPYMAGIC_CORE_H

#include <stddef.h>
#include <stdint.h>
#include <deque>
#include <string>

namespace spymagic
{

enum Consent
{
    CONSENT_PENDING = 0,
    CONSENT_GRANTED = 1,
    CONSENT_DENIED = 2,
};

enum ReportKind
{
    REPORT_INVALID_EVENT = 0,
    REPORT_QUEUE_OVERFLOW,
    REPORT_REJECTED,
    REPORT_SERVER_ERROR,
    REPORT_UNAUTHORIZED,
    REPORT_STORAGE_ERROR,
    REPORT_KIND_COUNT,
};

const char* ReportKindName(ReportKind kind);

static const uint32_t MAX_EVENT_NAME = 100;
static const uint32_t MAX_DETAIL = 32768;
static const uint32_t MAX_QUEUE_EVENTS = 500;
static const uint32_t MAX_QUEUE_BYTES = 1024 * 1024;
static const uint32_t MAX_BATCH_EVENTS = 30;
static const uint32_t MAX_BATCH_BYTES = 60000;
static const int MAX_PLATFORM = 127;
static const double MAX_USER_ID = 9007199254740992.0; // 2^53: exact in a Lua number and in JS

static const double SEND_AGE = 30.0;
static const double REQUEST_TIMEOUT = 60.0;
static const double BACKOFF_MIN = 5.0;
static const double BACKOFF_MAX = 300.0;
static const uint32_t SERVER_ERROR_ATTEMPTS = 5;
static const double SAVE_INTERVAL = 2.0;

bool IsValidUtf8(const char* s, size_t len);

// Lowercases a uuid the server accepts (version 1-5, variant 8, 9, a, b) into out[37]
bool NormalizeUuid(const char* uuid, char out[37]);

// Null when the name is fine, otherwise the reason
const char* CheckEventName(const char* name, size_t len);

struct Report
{
    ReportKind kind;
    uint32_t count;
    std::string message;
};

struct Request
{
    uint32_t id;
    std::string body;
    bool keepalive;
};

struct Stats
{
    uint32_t queued;
    uint32_t sent;
    uint32_t dropped;
    uint32_t failures;
    bool in_flight;
    double retry_in;
    int last_status; // of the last answer, 0 for none or no network
};

class Core
{
public:
    Core();

    // Web: every request goes with keepalive, and the saved queue marks a request in flight as delivered
    void SetKeepalive(bool keepalive);

    bool Start(const char* uuid, int platform, uint64_t user_id, double now, std::string* error);
    bool IsStarted() const { return m_Started; }
    const char* GetUuid() const { return m_Uuid; }

    bool SetUser(double user_id);
    bool SetPlatform(double platform);
    uint64_t GetUser() const { return m_UserId; }
    int GetPlatform() const { return m_Platform; }
    void SetConsent(Consent consent, double now);
    Consent GetConsent() const { return m_Consent; }
    void SetEnabled(bool enabled);
    bool IsEnabled() const { return m_Enabled; }

    // detail is JSON text or null. Returns false and the reason when the event is refused
    bool Track(const char* name, size_t name_len, const char* detail, size_t detail_len, bool urgent, int64_t time,
               double now, std::string* error);
    void Flush();

    uint32_t GetNextSid() const { return m_NextSid; }
    void SetNextSid(uint32_t sid);

    // App in the background or page hidden: send and save without waiting
    void Pause(double now);
    // Engine shutting down: save without waiting, start nothing
    void SaveNow();
    void Tick(double now);

    bool TakeRequest(Request* out);
    void OnResponse(uint32_t id, int status, double now);

    // erase: remove the saved queue instead of writing data
    bool TakeSave(std::string* out, bool* erase);
    void OnSaveFailed(const char* reason);

    bool TakeReport(Report* out);
    void ReportProblem(ReportKind kind, const std::string& message);

    // The saved queue of this game (at start) or of a closed tab (web)
    void Load(const char* data, size_t len, double now);

    Stats GetStats(double now) const;

private:
    struct Entry
    {
        uint64_t user_id;
        int platform;
        double queued_at;
        std::string json;
    };

    bool CanSend() const;
    bool WantsSend(double now) const;
    void StartRequest(double now);
    void RemoveHead(uint32_t count);
    void Trim();
    void MarkDirty();
    void Clear();
    std::string NamesOf(uint32_t from, uint32_t count) const;

    std::deque<Entry> m_Queue;
    uint32_t m_QueueBytes;

    char m_Uuid[37];
    uint64_t m_UserId;
    int m_Platform;
    Consent m_Consent;
    bool m_Started;
    bool m_Enabled;
    bool m_Blocked;
    bool m_Keepalive;

    uint32_t m_NextSid;
    uint32_t m_DrainCount;

    bool m_InFlight;
    uint32_t m_InFlightId;
    uint32_t m_InFlightCount;
    double m_SentAt;
    uint32_t m_NextRequestId;
    bool m_HasRequest;
    Request m_Request;

    uint32_t m_Failures;
    uint32_t m_BatchAttempts;
    double m_RetryAt;

    bool m_Dirty;
    bool m_Erase;
    bool m_SaveNow;
    double m_LastSave;
    double m_Now;

    std::deque<Report> m_Reports;
    uint32_t m_ReportCounts[REPORT_KIND_COUNT];

    int m_LastStatus;
    uint32_t m_Sent;
    uint32_t m_Dropped;
    uint32_t m_FailedRequests;
};

} // namespace spymagic

#endif
