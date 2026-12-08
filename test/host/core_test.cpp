// Host tests of the core against SPEC.md: no engine, fake clocks, answers given by hand. Run by test/host.sh.
#include "../../spymagic/src/core.h"

#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>

using namespace spymagic;

static int g_Checks = 0;
static int g_Fails = 0;
static const char* g_Case = "";

#define CHECK(cond)                                                                                                    \
    do                                                                                                                 \
    {                                                                                                                  \
        ++g_Checks;                                                                                                    \
        if (!(cond))                                                                                                   \
        {                                                                                                              \
            ++g_Fails;                                                                                                 \
            printf("FAIL [%s] %s:%d: %s\n", g_Case, __FILE__, __LINE__, #cond);                                       \
        }                                                                                                              \
    } while (0)

static const char* UUID = "6f1c2b3a-4d5e-4f60-8a7b-9c0d1e2f3a4b";

struct Harness
{
    Core core;
    double now;
    int64_t wall;
    std::string error;

    Harness() : now(1000), wall(1765000000) {}

    bool Start(uint64_t user = 0, int platform = 3)
    {
        return core.Start(UUID, platform, user, now, &error);
    }

    bool Track(const char* name, const char* detail = 0, bool urgent = false)
    {
        return core.Track(name, strlen(name), detail, detail ? strlen(detail) : 0, urgent, wall, now, &error);
    }

    void Advance(double seconds)
    {
        now += seconds;
        core.Tick(now);
    }

    bool Take(Request* request)
    {
        core.Tick(now);
        return core.TakeRequest(request);
    }

    void Answer(const Request& request, int status)
    {
        core.OnResponse(request.id, status, now);
    }

    std::vector<Report> Reports()
    {
        std::vector<Report> reports;
        Report report;

        while (core.TakeReport(&report))
            reports.push_back(report);

        return reports;
    }
};

static int CountEvents(const std::string& body)
{
    int count = 0;
    size_t at = 0;

    while ((at = body.find("\"sid\":", at)) != std::string::npos)
    {
        ++count;
        ++at;
    }

    return count;
}

static bool Contains(const std::string& s, const char* part)
{
    return s.find(part) != std::string::npos;
}

static void TestUtf8()
{
    g_Case = "utf8";
    CHECK(IsValidUtf8("", 0));
    CHECK(IsValidUtf8("abc", 3));
    CHECK(IsValidUtf8("\xd0\xbf\xd1\x80\xd0\xb8", 6));    // при
    CHECK(IsValidUtf8("\xf0\x9f\x98\x80", 4));            // emoji
    CHECK(!IsValidUtf8("\xd0", 1));                       // cut
    CHECK(!IsValidUtf8("\xc0\xaf", 2));                   // overlong /
    CHECK(!IsValidUtf8("\xe0\x80\xaf", 3));               // overlong
    CHECK(!IsValidUtf8("\xed\xa0\x80", 3));               // surrogate
    CHECK(!IsValidUtf8("\xf4\x90\x80\x80", 4));           // past U+10FFFF
    CHECK(!IsValidUtf8("\xff", 1));
    CHECK(!IsValidUtf8("a\x80", 2));
}

static void TestUuid()
{
    g_Case = "uuid";
    char out[37];
    CHECK(NormalizeUuid("6F1C2B3A-4D5E-4F60-8A7B-9C0D1E2F3A4B", out));
    CHECK(strcmp(out, UUID) == 0);
    CHECK(NormalizeUuid("6f1c2b3a-4d5e-1f60-bA7b-9c0d1e2f3a4b", out)); // v1, variant b
    CHECK(!NormalizeUuid("null", out));
    CHECK(!NormalizeUuid("", out));
    CHECK(!NormalizeUuid(0, out));
    CHECK(!NormalizeUuid("6f1c2b3a-4d5e-0f60-8a7b-9c0d1e2f3a4b", out)); // v0
    CHECK(!NormalizeUuid("6f1c2b3a-4d5e-6f60-8a7b-9c0d1e2f3a4b", out)); // v6
    CHECK(!NormalizeUuid("6f1c2b3a-4d5e-7f60-8a7b-9c0d1e2f3a4b", out)); // v7
    CHECK(!NormalizeUuid("6f1c2b3a-4d5e-4f60-0a7b-9c0d1e2f3a4b", out)); // variant 0
    CHECK(!NormalizeUuid("6f1c2b3a-4d5e-4f60-ca7b-9c0d1e2f3a4b", out)); // variant c
    CHECK(!NormalizeUuid("6f1c2b3a4d5e-4f60-8a7b-9c0d1e2f3a4b0", out));
    CHECK(!NormalizeUuid("6f1c2b3a-4d5e-4f60-8a7b-9c0d1e2f3a4g", out));

    Harness h;
    CHECK(!h.core.Start("null", 3, 0, h.now, &h.error));
    CHECK(!h.core.IsStarted());
    CHECK(!h.core.Start(UUID, 128, 0, h.now, &h.error));
    CHECK(h.Start());
    CHECK(!h.Start());
}

static void TestValidation()
{
    g_Case = "validation";
    Harness h;
    h.Start();

    CHECK(!h.Track(""));
    CHECK(!h.Track(" click"));
    CHECK(!h.Track("click "));
    CHECK(!h.Track("cl\tick"));
    CHECK(!h.Track("\xd0"));
    std::string long_name(101, 'a');
    CHECK(!h.Track(long_name.c_str()));
    CHECK(h.Track(std::string(100, 'a').c_str()));
    CHECK(h.Track("\xd0\xba\xd0\xbb\xd0\xb8\xd0\xba")); // клик
    CHECK(!h.Track("click", "\"text\""));
    CHECK(!h.Track("click", "{\"a\":\"\xff\"}"));
    CHECK(!h.Track("click", "{\"a\":1,\n\"b\":2}"));
    std::string big = "{\"a\":\"" + std::string(MAX_DETAIL, 'x') + "\"}";
    CHECK(!h.Track("click", big.c_str()));
    CHECK(h.Track("click", "{}"));
    CHECK(h.Track("click", "[1,2]"));

    std::vector<Report> reports = h.Reports();
    CHECK(reports.size() == 2); // 10 refusals: reported on the 1st and the 10th
    CHECK(reports[0].kind == REPORT_INVALID_EVENT && reports[0].count == 1 && reports[1].count == 10);
    CHECK(h.core.GetStats(h.now).queued == 4);

    for (int i = 0; i < 100; ++i)
        h.Track("");

    reports = h.Reports();
    CHECK(reports.size() == 1 && reports[0].count == 100);

    CHECK(!h.core.SetUser(-1));
    CHECK(!h.core.SetUser(1.5));
    CHECK(!h.core.SetUser(MAX_USER_ID * 2));
    CHECK(h.core.SetUser(42));
    CHECK(!h.core.SetPlatform(128));
    CHECK(h.core.SetPlatform(127));
}

static void TestEventFormat()
{
    g_Case = "format";
    Harness h;
    h.Start(7, 16);
    h.Track("level \"up\"\\", "{\"level\":5}");
    h.wall += 3;
    h.Track("click");
    h.core.Flush();

    Request request;
    CHECK(h.Take(&request));
    CHECK(request.body ==
          "{\"format\":1,\"uuid\":\"6f1c2b3a-4d5e-4f60-8a7b-9c0d1e2f3a4b\",\"user_id\":7,\"platform\":16,\"events\":["
          "{\"sid\":1,\"event\":\"level \\\"up\\\"\\\\\",\"detail\":{\"level\":5},\"time\":1765000000},"
          "{\"sid\":2,\"event\":\"click\",\"time\":1765000003}]}");
    CHECK(!request.keepalive);
}

static void TestTriggers()
{
    g_Case = "triggers";
    Harness h;
    Request request;

    // Nothing goes before the start
    for (int i = 0; i < 35; ++i)
        h.Track("before");

    CHECK(!h.Take(&request));
    h.Start(5, 9);

    // A full batch goes at once, the rest waits
    CHECK(h.Take(&request));
    CHECK(CountEvents(request.body) == 30);
    CHECK(Contains(request.body, "\"user_id\":5,\"platform\":9"));
    CHECK(!h.Take(&request)); // one request in flight
    h.Answer(request, 204);
    CHECK(h.core.GetStats(h.now).queued == 5);
    CHECK(!h.Take(&request));

    // The oldest event waited 30 s
    h.Advance(29.9);
    CHECK(!h.Take(&request));
    h.Advance(0.2);
    CHECK(h.Take(&request));
    CHECK(CountEvents(request.body) == 5);
    h.Answer(request, 204);
    CHECK(h.core.GetStats(h.now).queued == 0);
    CHECK(h.core.GetStats(h.now).sent == 35);
}

static void TestUrgentDrain()
{
    g_Case = "urgent";
    Harness h;
    h.Start();
    Request request;

    for (int i = 0; i < 29; ++i)
        h.Track("a");

    h.core.Tick(h.now);
    h.core.SetUser(77);

    // register: everything queued before it goes now, batch after batch, the new user in its own request
    h.Track("register", "{\"user_id\":77}", true);
    CHECK(h.Take(&request));
    CHECK(CountEvents(request.body) == 29);
    CHECK(Contains(request.body, "\"user_id\":0,"));
    h.Answer(request, 204);
    CHECK(h.Take(&request));
    CHECK(CountEvents(request.body) == 1);
    CHECK(Contains(request.body, "\"user_id\":77,"));
    CHECK(Contains(request.body, "register"));
    h.Answer(request, 204);

    // Then back to the usual rules
    h.Track("later");
    CHECK(!h.Take(&request));
}

static void TestBatchBytes()
{
    g_Case = "batch bytes";
    Harness h;
    h.Start();
    std::string detail = "{\"a\":\"" + std::string(20000, 'x') + "\"}";

    for (int i = 0; i < 4; ++i)
        h.Track("big", detail.c_str());

    h.core.Flush();
    Request request;
    int requests = 0;

    while (h.Take(&request))
    {
        CHECK(request.body.size() <= MAX_BATCH_BYTES);
        CHECK(CountEvents(request.body) >= 1);
        h.Answer(request, 204);
        ++requests;
    }

    CHECK(requests == 2);
    CHECK(h.core.GetStats(h.now).sent == 4);
}

static void TestRetries()
{
    g_Case = "retries";
    Harness h;
    h.Start();
    Request request;

    h.Track("a", 0, true);
    CHECK(h.Take(&request));
    CHECK(h.core.GetStats(h.now).last_status == 0);
    h.Answer(request, 0);
    CHECK(!h.Take(&request));
    h.Advance(4.9);
    CHECK(!h.Take(&request));
    h.Advance(0.2);
    CHECK(h.Take(&request)); // 5 s
    h.Answer(request, 503);
    CHECK(h.core.GetStats(h.now).last_status == 503);
    h.Advance(9.9);
    CHECK(!h.Take(&request));
    h.Advance(0.2);
    CHECK(h.Take(&request)); // 10 s

    // Network and 503 retry without a limit, the delay stops at 300 s
    for (int i = 0; i < 10; ++i)
    {
        h.Answer(request, 0);
        h.Advance(300);
        CHECK(h.Take(&request));
    }

    CHECK(h.core.GetStats(h.now).dropped == 0);
    h.Answer(request, 204);
    CHECK(h.core.GetStats(h.now).queued == 0);

    // After a success the delay starts from 5 s again
    h.Track("b", 0, true);
    CHECK(h.Take(&request));
    h.Answer(request, 0);
    h.Advance(5.1);
    CHECK(h.Take(&request));
    h.Answer(request, 204);
    h.Reports();
}

static void TestServerErrors()
{
    g_Case = "server errors";
    Harness h;
    h.Start();
    Request request;

    h.Track("poison", 0, true);
    h.Track("next");

    for (int attempt = 1; attempt <= 5; ++attempt)
    {
        CHECK(h.Take(&request));
        CHECK(CountEvents(request.body) == 2);
        h.Answer(request, 500);
        h.Advance(BACKOFF_MAX);
    }

    std::vector<Report> reports = h.Reports();
    CHECK(reports.size() == 1 && reports[0].kind == REPORT_SERVER_ERROR);
    CHECK(Contains(reports[0].message, "poison,next"));
    CHECK(h.core.GetStats(h.now).queued == 0);
    CHECK(h.core.GetStats(h.now).dropped == 2);
}

static void TestRejected()
{
    g_Case = "rejected";
    Harness h;
    h.Start();
    Request request;

    h.Track("a", 0, true);
    CHECK(h.Take(&request));
    h.Answer(request, 400);
    std::vector<Report> reports = h.Reports();
    CHECK(reports.size() == 1 && reports[0].kind == REPORT_REJECTED && Contains(reports[0].message, "status 400"));
    CHECK(h.core.GetStats(h.now).queued == 0);

    h.Track("b", 0, true);
    CHECK(h.Take(&request));
    h.Answer(request, 302);
    CHECK(h.core.GetStats(h.now).queued == 0);
}

static void TestUnauthorized()
{
    g_Case = "unauthorized";
    Harness h;
    h.Start();
    Request request;

    h.Track("a", 0, true);
    CHECK(h.Take(&request));
    h.Answer(request, 401);
    h.Track("b", 0, true);
    h.core.Flush();
    h.Advance(1000);
    CHECK(!h.Take(&request));
    CHECK(h.core.GetStats(h.now).queued == 2); // kept for a launch with the right token
    std::vector<Report> reports = h.Reports();
    CHECK(reports.size() == 1 && reports[0].kind == REPORT_UNAUTHORIZED);
}

static void TestTimeout()
{
    g_Case = "timeout";
    Harness h;
    h.Start();
    Request request, late;

    h.Track("a", 0, true);
    CHECK(h.Take(&late));
    h.Advance(REQUEST_TIMEOUT);
    h.Advance(BACKOFF_MIN);
    CHECK(h.Take(&request));
    CHECK(request.id != late.id);

    // The answer to the abandoned request changes nothing
    h.Answer(late, 204);
    CHECK(h.core.GetStats(h.now).queued == 1);
    h.Answer(request, 204);
    CHECK(h.core.GetStats(h.now).queued == 0);
}

static void TestOverflow()
{
    g_Case = "overflow";
    Harness h;
    char name[16];

    for (int i = 0; i < 600; ++i)
    {
        snprintf(name, sizeof(name), "e%d", i);
        h.Track(name);
    }

    Stats stats = h.core.GetStats(h.now);
    CHECK(stats.queued == MAX_QUEUE_EVENTS);
    CHECK(stats.dropped == 100);
    std::vector<Report> reports = h.Reports();
    CHECK(reports.size() == 3); // 1st, 10th, 100th
    CHECK(Contains(reports[0].message, "e0"));

    // The newest survive
    h.Start();
    h.core.Flush();
    Request request;
    CHECK(h.Take(&request));
    CHECK(Contains(request.body, "\"event\":\"e100\""));

    // Bytes too: 40 events of 30 KB are 1.2 MB
    Harness b;
    std::string detail = "{\"a\":\"" + std::string(30000, 'x') + "\"}";

    for (int i = 0; i < 40; ++i)
        b.Track("big", detail.c_str());

    CHECK(b.core.GetStats(b.now).queued < 40);
    CHECK(b.core.GetStats(b.now).queued >= 30);
}

static void TestOverflowKeepsInFlight()
{
    g_Case = "overflow in flight";
    Harness h;
    h.Start();
    Request request;

    for (int i = 0; i < 30; ++i)
        h.Track("first");

    CHECK(h.Take(&request));

    for (uint32_t i = 0; i < MAX_QUEUE_EVENTS; ++i)
        h.Track("more");

    h.Answer(request, 204);
    Stats stats = h.core.GetStats(h.now);
    CHECK(stats.sent == 30);
    CHECK(stats.queued == MAX_QUEUE_EVENTS - 30);
}

static void TestConsent()
{
    g_Case = "consent";
    Harness h;
    h.core.SetConsent(CONSENT_PENDING, h.now);
    h.Start();
    Request request;
    std::string data;
    bool erase = false;

    // Pending: memory only
    h.Track("a", 0, true);
    h.Advance(100);
    CHECK(!h.Take(&request));
    CHECK(!h.core.TakeSave(&data, &erase));
    CHECK(h.core.GetStats(h.now).queued == 1);

    // Granted: goes out and gets saved
    h.core.SetConsent(CONSENT_GRANTED, h.now);
    CHECK(h.Take(&request));
    h.Advance(SAVE_INTERVAL);
    CHECK(h.core.TakeSave(&data, &erase));
    CHECK(!erase);

    // Denied while a request is in flight: queue and file erased, the late answer is ignored
    h.Track("b");
    h.core.SetConsent(CONSENT_DENIED, h.now);
    CHECK(h.core.TakeSave(&data, &erase));
    CHECK(erase);
    h.Answer(request, 204);
    CHECK(h.core.GetStats(h.now).queued == 0);
    CHECK(h.core.GetStats(h.now).sent == 0);
    CHECK(!h.Track("c"));
    h.Advance(100);
    CHECK(!h.Take(&request));

    // Back to granted: collecting again
    h.core.SetConsent(CONSENT_GRANTED, h.now);
    CHECK(h.Track("d", 0, true));
    CHECK(h.Take(&request));
    CHECK(Contains(request.body, "\"d\""));
}

static void TestEnabled()
{
    g_Case = "enabled";
    Harness h;
    h.Start();
    Request request;

    h.Track("a", 0, true);
    h.core.SetEnabled(false);
    CHECK(!h.Track("b"));
    CHECK(h.error == "disabled");
    CHECK(!h.Take(&request));
    CHECK(h.core.GetStats(h.now).queued == 1);
    CHECK(h.Reports().empty());

    h.core.SetEnabled(true);
    CHECK(h.Take(&request));
}

static void TestSaveAndLoad()
{
    g_Case = "save";
    Harness h;
    h.Start(11, 16);
    std::string data;
    bool erase = false;

    h.Track("a", "{\"x\":\"\xd0\xbf\"}");
    CHECK(!h.core.TakeSave(&data, &erase)); // 2 s did not pass yet
    h.Advance(SAVE_INTERVAL);
    CHECK(h.core.TakeSave(&data, &erase));
    CHECK(!erase);
    CHECK(data == "spymagic 1 0\n11 16 {\"sid\":1,\"event\":\"a\",\"detail\":{\"x\":\"\xd0\xbf\"},\"time\":1765000000}\n");
    CHECK(!h.core.TakeSave(&data, &erase)); // nothing changed

    h.core.SetUser(12);
    h.Track("b");
    h.core.Pause(h.now); // no waiting for the interval
    CHECK(h.core.TakeSave(&data, &erase));

    // The next launch picks it up with the old ids and platform
    Harness next;
    next.Track("tracked before start");
    next.Start(12, 16);
    next.core.Load(data.data(), data.size(), next.now);
    next.core.Flush();
    Request request;
    CHECK(next.Take(&request));
    CHECK(Contains(request.body, "\"user_id\":11,\"platform\":16"));
    CHECK(CountEvents(request.body) == 1);
    next.Answer(request, 204);
    CHECK(next.Take(&request));
    CHECK(Contains(request.body, "\"user_id\":12,"));
    CHECK(Contains(request.body, "\"event\":\"b\""));
    CHECK(Contains(request.body, "tracked before start")); // after the saved ones
    CHECK(request.body.find("\"event\":\"b\"") < request.body.find("tracked before start"));
    next.Answer(request, 204);

    // Everything sent: the file goes away
    next.Advance(SAVE_INTERVAL);
    CHECK(next.core.TakeSave(&data, &erase));
    CHECK(erase);
}

static void TestLoadBroken()
{
    g_Case = "load broken";
    Harness h;
    h.Start();
    const char* data = "spymagic 1 0\n"
                       "1 2 {\"sid\":1,\"event\":\"ok\",\"time\":1}\n"
                       "x 2 {\"sid\":2,\"event\":\"bad\",\"time\":1}\n"
                       "1 200 {\"sid\":3,\"event\":\"bad\",\"time\":1}\n"
                       "1 2 not json\n"
                       "1 2 {\"sid\":4,\"event\":\"\xff\",\"time\":1}\n"
                       "1 2 {\"sid\":5,\"event\":\"ok2\",\"time\":1}";
    h.core.Load(data, strlen(data), h.now);
    CHECK(h.core.GetStats(h.now).queued == 2);
    std::vector<Report> reports = h.Reports();
    CHECK(reports.size() == 1 && reports[0].kind == REPORT_STORAGE_ERROR && Contains(reports[0].message, "4 broken"));

    Harness u;
    u.Start();
    const char* other = "spymagic 2 0\n1 2 {}\n";
    u.core.Load(other, strlen(other), u.now);
    CHECK(u.core.GetStats(u.now).queued == 0);
    std::string saved;
    bool erase = false;
    CHECK(u.core.TakeSave(&saved, &erase) && erase);

    // A refused player keeps nothing on disk
    Harness d;
    d.core.SetConsent(CONSENT_DENIED, d.now);
    d.Start();
    d.core.Load(data, strlen(data), d.now);
    CHECK(d.core.GetStats(d.now).queued == 0);
    CHECK(d.core.TakeSave(&saved, &erase) && erase);

    // Pending: the saved queue waits in memory and the file is left alone
    Harness p;
    p.core.SetConsent(CONSENT_PENDING, p.now);
    p.Start();
    p.core.Load(data, strlen(data), p.now);
    CHECK(p.core.GetStats(p.now).queued == 2);
    p.Advance(100);
    CHECK(!p.core.TakeSave(&saved, &erase));
}

static void TestKeepalive()
{
    g_Case = "keepalive";
    Harness h;
    h.core.SetKeepalive(true);
    h.Start();
    Request request;
    std::string data;
    bool erase = false;

    h.Track("a");
    h.Track("b");
    h.Track("c");

    // The page is hidden: the batch goes at once and the save marks it as in flight
    h.core.Pause(h.now);
    CHECK(h.core.TakeRequest(&request));
    CHECK(request.keepalive);
    CHECK(CountEvents(request.body) == 3);
    h.Track("d");
    h.core.Pause(h.now);
    CHECK(h.core.TakeSave(&data, &erase));
    CHECK(data.compare(0, 13, "spymagic 1 3\n") == 0);

    // The page died: the next one skips the three in flight
    Harness next;
    next.Start();
    next.core.Load(data.data(), data.size(), next.now);
    next.core.Flush();
    CHECK(next.Take(&request));
    CHECK(CountEvents(request.body) == 1);
    CHECK(Contains(request.body, "\"event\":\"d\""));

    // The page lived and the request failed: the marker goes away with the next save
    h.Answer(request, 0);
    h.core.OnResponse(1, 0, h.now);
    h.core.Pause(h.now);
    h.core.TakeRequest(&request);
    CHECK(h.core.TakeSave(&data, &erase));
}

static void TestKeepaliveWhileFailing()
{
    g_Case = "keepalive failing";
    Harness h;
    h.core.SetKeepalive(true);
    h.Start();
    Request request;
    std::string data;
    bool erase = false;

    // The server is down: the request at closing time is not counted as delivered
    h.Track("a", 0, true);
    CHECK(h.Take(&request));
    h.Answer(request, 503);
    h.core.Pause(h.now);
    CHECK(h.core.TakeRequest(&request));
    CHECK(h.core.TakeSave(&data, &erase));
    CHECK(data.compare(0, 13, "spymagic 1 0\n") == 0);

    Harness next;
    next.Start();
    next.core.Load(data.data(), data.size(), next.now);
    CHECK(next.core.GetStats(next.now).queued == 1);
}

static void TestPauseIgnoresBackoff()
{
    g_Case = "pause";
    Harness h;
    h.Start();
    Request request;

    h.Track("a", 0, true);
    CHECK(h.Take(&request));
    h.Answer(request, 0);
    CHECK(!h.Take(&request));
    h.core.Pause(h.now);
    CHECK(h.core.TakeRequest(&request));
}

static void TestSidHandover()
{
    g_Case = "sid";
    Harness h;
    h.core.SetNextSid(5);
    h.core.SetNextSid(3);
    CHECK(h.core.GetNextSid() == 5);
    h.Start();
    h.Track("a", 0, true);
    Request request;
    CHECK(h.Take(&request));
    CHECK(Contains(request.body, "\"sid\":5,"));
}

int main()
{
    TestUtf8();
    TestUuid();
    TestValidation();
    TestEventFormat();
    TestTriggers();
    TestUrgentDrain();
    TestBatchBytes();
    TestRetries();
    TestServerErrors();
    TestRejected();
    TestUnauthorized();
    TestTimeout();
    TestOverflow();
    TestOverflowKeepsInFlight();
    TestConsent();
    TestEnabled();
    TestSaveAndLoad();
    TestLoadBroken();
    TestKeepalive();
    TestKeepaliveWhileFailing();
    TestPauseIgnoresBackoff();
    TestSidHandover();

    printf("core: %d checks, %d failed\n", g_Checks, g_Fails);
    return g_Fails == 0 ? 0 : 1;
}
