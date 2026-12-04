#include "PenaltyReplay.h"
#include "InternalsPlugin.hpp"
#include "Config.h"
#include "Log.h"
#include "ReplayInfo.h"
#include <Windows.h>
#include <atomic>
#include <cstring>
#include <string>
#include <vector>

namespace
{
    const double kMaxAheadSeconds = 60;  // a record this far past the session clock is an earlier run's
    const size_t kBufBytes = 1 << 20;    // far more than one tick (6 KB seen with 27 events)
    const int kMaxReadsPerPoll = 16;     // catching up mid-session: 16 MB a call
    const ULONGLONG kReadEveryMs = 2000; // opening the file costs ~5 ms (measured, any size)
    const size_t kMaxStart = 400;        // the tick stream starts within the first bytes
    const int kStartTicks = 20;          // this many clean ticks in a row = the start

    SRWLOCK s_lock = SRWLOCK_INIT;       // the penalty list below
    std::atomic<bool> s_active{ false }; // a session is running and the feature is on
    std::atomic<double> s_et{ 0.0 };     // session clock at the last scoring tick
    std::atomic<int> s_playerId{ -1 };   // your car's slot (= mID)

    // Your penalties to serve (under s_lock), oldest first.
    const int kMaxPenalties = 8;
    PenaltyReplay::Penalty s_pen[kMaxPenalties];
    int s_penCount = 0;

    // Held while the file is open, so Clear() returns only once it is closed.
    SRWLOCK s_ioLock = SRWLOCK_INIT;

    // Poller thread, or Clear(): under s_ioLock.
    std::wstring s_path;
    unsigned long long s_offset = 0;     // file position of the next unread tick
    bool s_started = false;              // the start of the tick stream was found
    bool s_lost = false;                 // the stream did not parse: this file is given up on
    std::vector<unsigned char> s_buf;
    ULONGLONG s_nextRead = 0;

    // Scoring thread only.
    long s_session = -1;
    double s_lastET = -1.0;

    float ReadF32(const unsigned char* p) { float v; memcpy(&v, p, 4); return v; }

    // One tick = f32 time, u16 event count, then the events: car id, 9-bit
    // payload length (byte 1 + bit 0 of byte 2), type in byte 2, class in byte
    // 3, sub-tick, payload. Returns the tick's size, 0 = not all there yet,
    // -1 = not a tick. Calls onEvent(t, id, b2, b3, payload, length).
    template <class OnEvent>
    long long Tick(const unsigned char* d, size_t n, OnEvent onEvent)
    {
        if (n < 6) return 0;
        const float t = ReadF32(d);
        const unsigned count = d[4] | (d[5] << 8);
        if (!(t > -1.0f && t < 1.0e6f) || count == 0 || count > 1024) return -1;
        size_t o = 6;
        for (unsigned i = 0; i < count; ++i)
        {
            if (o + 5 > n) return 0;
            const size_t len = d[o + 1] | (static_cast<size_t>(d[o + 2] & 1) << 8);
            if (o + 5 + len > n) return 0;
            // The low 3 bits of byte 3 and the top bit of byte 2 vary between
            // replays, so they are normalised away, not checked.
            onEvent(t, d[o], static_cast<unsigned char>(d[o + 2] & 0x7F),
                    static_cast<unsigned char>(d[o + 3] & 0xF8), d + o + 5, len);
            o += 5 + len;
        }
        return static_cast<long long>(o);
    }

    // Takes whole ticks from the buffer; returns the bytes used, -1 = lost.
    long long TakeTicks(const unsigned char* d, size_t n)
    {
        const double limit = s_et.load(std::memory_order_relaxed) + kMaxAheadSeconds;
        size_t o = 0;
        const int player = s_playerId.load(std::memory_order_relaxed);
        for (;;)
        {
            // Only a whole tick counts: what a cut-off one has is dropped here
            // and read again with the rest of it.
            struct PenEvent { int type; float t; PenaltyReplay::Penalty pen; } pens[8];
            int penCount = 0;
            const long long size = Tick(d + o, n - o,
                [&](float t, unsigned char id, unsigned char b2, unsigned char b3, const unsigned char* p, size_t len)
                {
                    // Your penalties: class 2, type 5/6 given, 7 served.
                    const int type = b2 >> 1;
                    if (id == player && (b3 >> 5) == 2 && penCount < 8
                        && (((type == 5 || type == 6) && len >= 3) || (type == 7 && len >= 1)))
                    {
                        PenEvent& e = pens[penCount++];
                        e.type = type;
                        e.t = t;
                        e.pen.driveThrough = type == 7 ? p[0] == 1 : (p[0] & 0x40) != 0;
                        e.pen.seconds = type == 7 || e.pen.driveThrough ? 0 : (p[0] & 0x3F);
                        if (type == 5)
                        {
                            size_t k = 0;
                            for (; k + 3 < len && k + 1 < sizeof(e.pen.reason) && p[3 + k] >= 0x20 && p[3 + k] < 0x7F; ++k)
                                e.pen.reason[k] = static_cast<char>(p[3 + k]);
                            e.pen.reason[k] = '\0';
                        }
                    }
                });
            if (size < 0) return -1;
            if (size == 0) return static_cast<long long>(o);
            if (penCount)
            {
                AcquireSRWLockExclusive(&s_lock);
                for (int i = 0; i < penCount; ++i)
                {
                    if (pens[i].t >= limit) continue;
                    if (pens[i].type == 7)
                    {
                        // The oldest of the served kind goes (rF2 serves the first).
                        int k = 0;
                        while (k < s_penCount && s_pen[k].driveThrough != pens[i].pen.driveThrough) ++k;
                        if (k == s_penCount) k = 0;
                        if (s_penCount > 0)
                        {
                            for (int j = k + 1; j < s_penCount; ++j) s_pen[j - 1] = s_pen[j];
                            --s_penCount;
                        }
                    }
                    else if (s_penCount < kMaxPenalties)
                        s_pen[s_penCount++] = pens[i].pen;
                }
                ReleaseSRWLockExclusive(&s_lock);
            }
            o += static_cast<size_t>(size);
        }
    }

    // First offset in the buffer where the ticks parse cleanly; -1 = none yet.
    long long FindStart(const unsigned char* d, size_t n)
    {
        for (size_t s = 16; s < kMaxStart && s < n; ++s)
        {
            size_t o = s;
            int ticks = 0;
            float last = -1.0f;
            for (; ticks < kStartTicks; ++ticks)
            {
                const long long size = Tick(d + o, n - o,
                    [](float, unsigned char, unsigned char, unsigned char, const unsigned char*, size_t) {});
                if (size <= 0) break;
                const float t = ReadF32(d + o);
                if (t < last - 5.0f) break;   // steps back of up to 1.5 s are normal
                last = t;
                o += static_cast<size_t>(size);
            }
            if (ticks == kStartTicks) return static_cast<long long>(s);
        }
        return -1;
    }

    void ForgetValues()
    {
        AcquireSRWLockExclusive(&s_lock);
        s_penCount = 0;
        ReleaseSRWLockExclusive(&s_lock);
    }

    void StartFile(const std::wstring& path)
    {
        s_path = path;
        s_offset = 0;
        s_started = false;
        s_lost = false;
    }

    // False = more is waiting (catching up), true = read to the end.
    bool ReadOn()
    {
        // Every share mode: rF2 must be able to write, rename and delete the
        // file exactly as if this handle did not exist.
        HANDLE f = CreateFileW(s_path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                               nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (f == INVALID_HANDLE_VALUE) return true;
        struct Closer { HANDLE h; ~Closer() { CloseHandle(h); } } closer{ f };

        LARGE_INTEGER size;
        if (!GetFileSizeEx(f, &size)) return true;
        if (static_cast<unsigned long long>(size.QuadPart) < s_offset)
        {
            StartFile(std::wstring(s_path));   // a new file under the same name
            ForgetValues();
        }
        if (s_lost)
        {
            s_offset = static_cast<unsigned long long>(size.QuadPart);   // only watched for a new file now
            return true;
        }
        if (s_buf.empty()) s_buf.resize(kBufBytes);

        for (int i = 0; i < kMaxReadsPerPoll; ++i)
        {
            OVERLAPPED at = {};
            at.Offset = static_cast<DWORD>(s_offset);
            at.OffsetHigh = static_cast<DWORD>(s_offset >> 32);
            DWORD got = 0;
            if (!ReadFile(f, s_buf.data(), static_cast<DWORD>(s_buf.size()), &got, &at) || got == 0) return true;
            size_t from = 0;
            if (!s_started)
            {
                const long long start = FindStart(s_buf.data(), got);
                if (start < 0)
                {
                    s_lost = got == s_buf.size();   // a full buffer and still no stream
                    if (s_lost) Log::Write("PenaltyReplay: no tick stream in the live replay -- penalty kind not shown");
                    return true;
                }
                s_started = true;
                from = static_cast<size_t>(start);
                Log::Write("PenaltyReplay: reading the live replay (stream starts at byte %lld)", start);
            }
            const long long used = TakeTicks(s_buf.data() + from, got - from);
            if (used < 0 || (used == 0 && from == 0 && got == s_buf.size()))
            {
                s_lost = true;
                ForgetValues();   // no value rather than a wrong one
                Log::Write("PenaltyReplay: lost the live replay's tick stream near byte %llu", s_offset);
                return true;
            }
            s_offset += from + static_cast<unsigned long long>(used);
            if (got < s_buf.size()) return true;   // caught up
        }
        return false;
    }
}

void PenaltyReplay::Poll()
{
    if (!g_gearDisplayConfig.showPenaltyKind)
    {
        // Off: next time on, the file is read again from its start.
        AcquireSRWLockExclusive(&s_ioLock);
        if (!s_path.empty() || !s_buf.empty()) { StartFile(std::wstring()); s_buf = std::vector<unsigned char>(); }
        ReleaseSRWLockExclusive(&s_ioLock);
        return;
    }
    if (!s_active.load()) return;
    const ULONGLONG now = GetTickCount64();
    if (now < s_nextRead) return;
    s_nextRead = now + kReadEveryMs;
    AcquireSRWLockExclusive(&s_ioLock);
    try
    {
        // Checked again inside the lock: Clear() may just have run.
        if (s_active.load())
        {
            const std::wstring path = ReplayInfo::LiveFile();
            if (!path.empty() && path != s_path)
            {
                StartFile(path);
                ForgetValues();
            }
            if (!path.empty() && !ReadOn()) s_nextRead = now;
        }
    }
    catch (...) {}   // out of memory: this pass is skipped
    ReleaseSRWLockExclusive(&s_ioLock);
}

void PenaltyReplay::OnScoring(const ScoringInfoV01& info)
{
    if (!g_gearDisplayConfig.showPenaltyKind || !info.mVehicle)
    {
        s_active.store(false);
        return;
    }
    const bool newRun = info.mSession != s_session || info.mCurrentET < s_lastET - 5.0;
    s_session = info.mSession;
    s_lastET = info.mCurrentET;
    s_et.store(info.mCurrentET, std::memory_order_relaxed);

    long playerId = -1;
    AcquireSRWLockExclusive(&s_lock);
    if (newRun)
        s_penCount = 0;
    for (long i = 0; i < info.mNumVehicles; ++i)
    {
        const VehicleScoringInfoV01& v = info.mVehicle[i];
        if (!v.mIsPlayer || v.mID < 0 || v.mID >= 255) continue;   // 255 is the session's own id
        playerId = v.mID;
        // rF2's own count is the truth: none left, none listed; fewer than
        // listed (served before its record came), the oldest go.
        const int left = v.mNumPenalties > 0 ? v.mNumPenalties : 0;
        if (left < s_penCount)
        {
            const int drop = s_penCount - left;
            for (int j = drop; j < s_penCount; ++j) s_pen[j - drop] = s_pen[j];
            s_penCount = left;
        }
        break;
    }
    if (playerId != s_playerId.load(std::memory_order_relaxed))
        s_penCount = 0;              // another car is yours now
    ReleaseSRWLockExclusive(&s_lock);
    s_playerId.store(static_cast<int>(playerId), std::memory_order_relaxed);

    // Not once the session is over (8): rF2 is about to save the replay.
    s_active.store(info.mGamePhase != 8);
}

void PenaltyReplay::Clear()
{
    s_active.store(false);
    // Waits out a read in progress, so rF2 never finds the file open here
    // when it saves the replay.
    AcquireSRWLockExclusive(&s_ioLock);
    StartFile(std::wstring());   // rF2 gives the next session's file the same name
    ReleaseSRWLockExclusive(&s_ioLock);
    ForgetValues();
}

int PenaltyReplay::Penalties(Penalty* out, int max)
{
    AcquireSRWLockShared(&s_lock);
    const int n = s_penCount < max ? s_penCount : max;
    for (int i = 0; i < n; ++i) out[i] = s_pen[i];
    ReleaseSRWLockShared(&s_lock);
    return n;
}
