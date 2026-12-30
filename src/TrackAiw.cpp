// Reads a track's AI path (map, road edges, pit limits) out of its .mas
// archive: see TrackAiw.h. In order: unzip, archive reader, list of installed
// layouts, AI file parser, and the public functions.
#include "TrackAiw.h"
#include "Log.h"
#include <Windows.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>

namespace
{
    // ---------------------------------------------------------------- inflate
    // RFC 1951 (deflate) inside RFC 1950 (zlib): stored, fixed and dynamic
    // Huffman blocks. Canonical codes decoded one bit at a time from per-length
    // counts, the way zlib's reference "puff" does it.
    struct Bits
    {
        const unsigned char* p; size_t n, at = 0; unsigned buf = 0; int cnt = 0; bool bad = false;
        int Get(int need)
        {
            unsigned v = buf;
            while (cnt < need)
            {
                if (at >= n) { bad = true; return 0; }
                v |= static_cast<unsigned>(p[at++]) << cnt;
                cnt += 8;
            }
            buf = v >> need;
            cnt -= need;
            return static_cast<int>(v & ((1u << need) - 1));
        }
    };
    struct Huff { short count[16]; short symbol[320]; };

    // Builds a table from code lengths; false if over-subscribed.
    bool Build(Huff& h, const short* len, int n)
    {
        memset(h.count, 0, sizeof(h.count));
        for (int s = 0; s < n; ++s) h.count[len[s]]++;
        if (h.count[0] == n) return true;               // no codes: fine if never used
        int left = 1;
        for (int l = 1; l < 16; ++l) { left <<= 1; left -= h.count[l]; if (left < 0) return false; }
        short offs[16]; offs[1] = 0;
        for (int l = 1; l < 15; ++l) offs[l + 1] = static_cast<short>(offs[l] + h.count[l]);
        for (int s = 0; s < n; ++s) if (len[s]) h.symbol[offs[len[s]]++] = static_cast<short>(s);
        return true;
    }
    int Decode(Bits& b, const Huff& h)
    {
        int code = 0, first = 0, index = 0;
        for (int l = 1; l < 16; ++l)
        {
            code |= b.Get(1);
            if (b.bad) return -1;
            const int count = h.count[l];
            if (code - count < first) return h.symbol[index + (code - first)];
            index += count; first += count; first <<= 1; code <<= 1;
        }
        return -1;
    }
    const short kLenBase[29] = { 3,4,5,6,7,8,9,10,11,13,15,17,19,23,27,31,35,43,51,59,67,83,99,115,131,163,195,227,258 };
    const short kLenExtra[29] = { 0,0,0,0,0,0,0,0,1,1,1,1,2,2,2,2,3,3,3,3,4,4,4,4,5,5,5,5,0 };
    const short kDistBase[30] = { 1,2,3,4,5,7,9,13,17,25,33,49,65,97,129,193,257,385,513,769,1025,1537,2049,3073,4097,6145,8193,12289,16385,24577 };
    const short kDistExtra[30] = { 0,0,0,0,1,1,2,2,3,3,4,4,5,5,6,6,7,7,8,8,9,9,10,10,11,11,12,12,13,13 };

    // 'limit': the size the archive says the file has; a damaged stream that
    // unpacks to more is dropped there instead of filling the memory.
    bool Codes(Bits& b, std::vector<unsigned char>& out, const Huff& lc, const Huff& dc, size_t limit)
    {
        for (;;)
        {
            if (out.size() > limit) return false;
            int sym = Decode(b, lc);
            if (sym < 0) return false;
            if (sym < 256) { out.push_back(static_cast<unsigned char>(sym)); continue; }
            if (sym == 256) return true;
            sym -= 257;
            if (sym >= 29) return false;
            const int len = kLenBase[sym] + b.Get(kLenExtra[sym]);
            const int ds = Decode(b, dc);
            if (ds < 0 || ds >= 30) return false;
            const size_t dist = static_cast<size_t>(kDistBase[ds] + b.Get(kDistExtra[ds]));
            if (b.bad || dist > out.size()) return false;
            const size_t from = out.size() - dist;
            for (int k = 0; k < len; ++k) out.push_back(out[from + k]);
        }
    }

    bool RawInflate(Bits& b, std::vector<unsigned char>& out, size_t limit)
    {
        int last;
        do
        {
            last = b.Get(1);
            const int type = b.Get(2);
            if (b.bad) return false;
            if (type == 0)
            {
                b.buf = 0; b.cnt = 0;                   // to a byte boundary
                if (b.at + 4 > b.n) return false;
                const unsigned len = b.p[b.at] | (b.p[b.at + 1] << 8);
                const unsigned nlen = b.p[b.at + 2] | (b.p[b.at + 3] << 8);
                b.at += 4;
                if (len != (~nlen & 0xFFFF) || b.at + len > b.n) return false;
                out.insert(out.end(), b.p + b.at, b.p + b.at + len);
                b.at += len;
            }
            else if (type == 1)
            {
                // Filled by the constructor: the track and the car reader
                // threads both come here, and C++ lets only one of them
                // build a static while the other waits.
                struct Fixed
                {
                    Huff lc, dc;
                    Fixed()
                    {
                        short l[288];
                        for (int s = 0; s < 144; ++s) l[s] = 8;
                        for (int s = 144; s < 256; ++s) l[s] = 9;
                        for (int s = 256; s < 280; ++s) l[s] = 7;
                        for (int s = 280; s < 288; ++s) l[s] = 8;
                        Build(lc, l, 288);
                        for (int s = 0; s < 30; ++s) l[s] = 5;
                        Build(dc, l, 30);
                    }
                };
                static const Fixed fixed;
                if (!Codes(b, out, fixed.lc, fixed.dc, limit)) return false;
            }
            else if (type == 2)
            {
                const int nlen = b.Get(5) + 257, ndist = b.Get(5) + 1, ncode = b.Get(4) + 4;
                if (b.bad || nlen > 286 || ndist > 30) return false;
                static const short order[19] = { 16,17,18,0,8,7,9,6,10,5,11,4,12,3,13,2,14,1,15 };
                short len[320] = {};
                for (int i = 0; i < ncode; ++i) len[order[i]] = static_cast<short>(b.Get(3));
                Huff lencode, lc, dc;
                if (!Build(lencode, len, 19)) return false;
                int i = 0;
                while (i < nlen + ndist)
                {
                    int sym = Decode(b, lencode);
                    if (sym < 0) return false;
                    if (sym < 16) { len[i++] = static_cast<short>(sym); continue; }
                    short v = 0; int rep;
                    if (sym == 16) { if (i == 0) return false; v = len[i - 1]; rep = 3 + b.Get(2); }
                    else if (sym == 17) rep = 3 + b.Get(3);
                    else rep = 11 + b.Get(7);
                    if (i + rep > nlen + ndist) return false;
                    while (rep--) len[i++] = v;
                }
                if (len[256] == 0) return false;
                if (!Build(lc, len, nlen) || !Build(dc, len + nlen, ndist)) return false;
                if (!Codes(b, out, lc, dc, limit)) return false;
            }
            else return false;
            if (out.size() > limit) return false;
        } while (!last);
        return true;
    }

    // ---------------------------------------------------------------- MAS 2.90
    // The two scrambling keys, as in MAS2Reader.cs. Fixed data: one wrong byte
    // and nothing reads.
    //
    // The archive: bytes 0-15 the type "GMOTOR_MAS_2.90" XOR (kFtk >> 1), 16
    // and 20 two u32 seeds, 120 the table's size in bytes, 124 the table, then
    // the files one after the other in table order. A table entry is 256
    // bytes: name at 16 (128 long), unpacked size at 252, packed size at 260.
    const unsigned char kFtk[16] = { 0x42,0xF8,0x95,0x20,0xDE,0x5F,0xC1,0x10,0xD9,0xC8,0xAE,0xD0,0x0F,0x0D,0x70,0xAB };
    const unsigned char kFhk[256] = {
        0xB8,0xA8,0x8B,0x07,0x8A,0x0E,0xF2,0x11,0x68,0xFB,0xBC,0xDB,0x12,0xD0,0xB6,0xB3,0x9F,0x69,0x55,0x5F,0xC7,0xCA,0x61,0xAD,0x3C,0x56,
        0xC1,0xDF,0x46,0x13,0x28,0x1C,0x4B,0x20,0x3B,0x75,0xAC,0xE7,0x3E,0x9A,0xB1,0x8D,0xE1,0x6E,0x6F,0x14,0xC0,0x88,0x97,0x95,0x6B,0xB0,
        0xD7,0x64,0x17,0x30,0xA4,0xCE,0x66,0x9E,0x70,0x03,0x1E,0xEC,0xE9,0xDE,0x5A,0xB2,0x90,0xA2,0xBA,0x4A,0x2A,0xF8,0x6D,0xE6,0x23,0x59,
        0x7A,0xEE,0xF6,0xDA,0x3A,0x60,0xB5,0xFE,0x06,0x2B,0xEA,0xD4,0xE3,0x72,0x62,0x27,0xA1,0x4C,0x0B,0x3D,0x8F,0x34,0xEB,0x15,0x18,0x39,
        0xC5,0x22,0x58,0x94,0xF5,0x42,0xA3,0xC2,0x25,0x87,0x81,0x48,0x93,0x02,0xD6,0xC9,0x71,0x7D,0x35,0xBD,0xD3,0x09,0x9D,0x7F,0x53,0xCD,
        0xAE,0x21,0x4E,0x77,0xE8,0x43,0xD1,0xB9,0xFF,0x33,0xBB,0xF7,0x8C,0xB4,0xBF,0xD9,0xAB,0x4F,0x4D,0xE0,0x6A,0xD5,0xF3,0xD8,0xC6,0x08,
        0x83,0x1D,0xFA,0x05,0x41,0xCB,0xD2,0xF9,0xC3,0x84,0x65,0x40,0x49,0x54,0xCC,0xEF,0x0F,0xA6,0xA9,0xAF,0x5C,0x91,0x1A,0x36,0xBE,0x01,
        0x2F,0x16,0x1F,0xA5,0xFD,0x45,0x96,0x52,0x79,0xE5,0x10,0x1B,0x67,0x63,0x24,0x32,0x80,0x9C,0x2E,0x47,0x57,0x2D,0x8E,0x7E,0xE4,0x78,
        0xA0,0x99,0xDC,0xB7,0xFC,0x76,0xF4,0x19,0x3F,0xAA,0x5D,0x04,0x26,0x7C,0xF0,0xF1,0x37,0xA7,0xED,0x86,0xDD,0x98,0xC4,0x82,0x89,0x31,
        0x5B,0x74,0x0C,0x92,0x0D,0x6C,0x38,0xCF,0x51,0x2C,0x7B,0x44,0x50,0x0A,0x9B,0x5E,0x00,0x73,0x29,0x85,0xC8,0xE2 };

    struct MasFile { std::string name; unsigned long long offset; unsigned csize, usize; };

    bool ReadAt(HANDLE f, unsigned long long at, void* dst, DWORD n)
    {
        OVERLAPPED o = {};
        o.Offset = static_cast<DWORD>(at);
        o.OffsetHigh = static_cast<DWORD>(at >> 32);
        DWORD got = 0;
        return ReadFile(f, dst, n, &got, &o) && got == n;
    }

    // The archive's file list; false if it is not a MAS 2.90 archive.
    bool ReadTable(HANDLE f, std::vector<MasFile>& files)
    {
        unsigned char head[124];
        if (!ReadAt(f, 0, head, sizeof(head))) return false;
        char type[17] = {};
        int k = 0;
        for (int i = 0; i < 16; ++i)
        {
            const char c = static_cast<char>(head[i] ^ (kFtk[i] >> 1));
            if (c) type[k++] = c;
        }
        if (strncmp(type, "GMOTOR_MAS_2.90", 15) != 0) return false;
        uint64_t s1, s2; uint32_t a, b; int32_t bsize;
        memcpy(&a, head + 16, 4); memcpy(&b, head + 20, 4); memcpy(&bsize, head + 120, 4);
        s1 = a < 64 ? a + 64ull : a;
        s2 = b < 64 ? b + 64ull : b;
        if (bsize <= 0 || bsize > (64 << 20)) return false;
        std::vector<unsigned char> hdr(static_cast<size_t>(bsize) + 8, 0);
        if (!ReadAt(f, 124, hdr.data(), static_cast<DWORD>(bsize))) return false;
        for (uint64_t i = 0; i < static_cast<uint64_t>(bsize); ++i)
        {
            const unsigned ind = static_cast<unsigned>((i + i / 256) % 256);
            const unsigned c = static_cast<unsigned>(i & 0x3F);
            uint64_t v = static_cast<uint64_t>(kFhk[ind]) << c;
            const uint64_t vh = (i >> 32) | (s2 & (v >> 32));
            const uint64_t vl = i | (s1 & v);
            v = vl | (vh << 32);
            hdr[static_cast<size_t>(i)] ^= static_cast<unsigned char>((v >> c) & 0xFF);
        }
        unsigned long long pos = 124ull + static_cast<unsigned>(bsize);
        for (int n = 0; n < bsize / 256; ++n)
        {
            const unsigned char* e = hdr.data() + n * 256;
            MasFile m;
            m.name.assign(reinterpret_cast<const char*>(e + 16), strnlen(reinterpret_cast<const char*>(e + 16), 128));
            memcpy(&m.usize, e + 252, 4);
            // 260 is past this entry's 256 bytes, but right: the table ends in
            // 12 extra bytes, so it is there for the last entry too.
            memcpy(&m.csize, e + 260, 4);
            m.offset = pos;
            pos += m.csize;
            files.push_back(m);
        }
        return true;
    }

    // One file's contents, unpacked when its two sizes differ. The 64 MB limit
    // (here and for the table) only guards against a damaged archive.
    bool ReadEntry(HANDLE f, const MasFile& m, std::string& out)
    {
        if (m.csize > (64u << 20) || m.usize > (64u << 20)) return false;
        std::vector<unsigned char> raw(m.csize);
        if (m.csize && !ReadAt(f, m.offset, raw.data(), m.csize)) return false;
        if (m.csize == m.usize) { out.assign(raw.begin(), raw.end()); return true; }
        std::vector<unsigned char> body;
        if (!TrackAiw::Inflate(raw.data(), raw.size(), body, m.usize)) return false;
        out.assign(body.begin(), body.end());
        return true;
    }

    // ---------------------------------------------------------------- index
    // Every installed layout that has an AI path. Kept for the whole run.
    // s_lock guards s_index/s_indexed (Load), s_roadLock the published road.
    struct Layout { std::string track; std::wstring mas; MasFile aiw; float normalKph, raceKph, qualKph; };
    std::atomic<long> s_session{ -1 };
    SRWLOCK s_roadLock = SRWLOCK_INIT;
    std::shared_ptr<const TrackAiw::Road> s_road;
    char s_track[64] = {};      // the track being driven (SetTrack), under s_roadLock
    std::vector<Layout> s_index;
    bool s_indexed = false;
    SRWLOCK s_lock = SRWLOCK_INIT;

    bool EndsWithI(const std::string& s, const char* ext)
    {
        const size_t n = strlen(ext);
        return s.size() >= n && _stricmp(s.c_str() + s.size() - n, ext) == 0;
    }
    std::string Stem(const std::string& path)
    {
        size_t a = path.find_last_of("\\/");
        a = a == std::string::npos ? 0 : a + 1;
        const size_t b = path.find_last_of('.');
        return path.substr(a, b == std::string::npos || b < a ? std::string::npos : b - a);
    }
    std::string Trim(const std::string& s)
    {
        size_t a = 0, b = s.size();
        while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '"')) ++a;
        while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '"')) --b;
        return s.substr(a, b - a);
    }
    // "TrackName = Monza // comment" from a .gdb (any key).
    std::string GdbValue(const std::string& text, const char* key);
    std::string GdbTrackName(const std::string& text) { return GdbValue(text, "TrackName"); }
    std::string GdbValue(const std::string& text, const char* key)
    {
        size_t at = 0;
        while (at < text.size())
        {
            size_t end = text.find('\n', at);
            if (end == std::string::npos) end = text.size();
            std::string line = text.substr(at, end - at);
            at = end + 1;
            const size_t c = line.find("//");
            if (c != std::string::npos) line.resize(c);
            const size_t eq = line.find('=');
            if (eq == std::string::npos) continue;
            if (_stricmp(Trim(line.substr(0, eq)).c_str(), key) == 0)
                return Trim(line.substr(eq + 1));
        }
        return std::string();
    }

    // Adds the archive's layouts to s_index: each .gdb with the .aiw of the
    // same file name (or the only one, when there is just one of each).
    void IndexArchive(const std::wstring& path)
    {
        HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                               nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (f == INVALID_HANDLE_VALUE) return;
        std::vector<MasFile> files;
        if (ReadTable(f, files))
        {
            std::vector<const MasFile*> gdbs, aiws;
            for (const MasFile& m : files)
            {
                if (EndsWithI(m.name, ".gdb")) gdbs.push_back(&m);
                else if (EndsWithI(m.name, ".aiw")) aiws.push_back(&m);
            }
            for (const MasFile* g : gdbs)
            {
                const MasFile* aiw = nullptr;
                for (const MasFile* a : aiws)
                    if (_stricmp(Stem(a->name).c_str(), Stem(g->name).c_str()) == 0) aiw = a;
                if (!aiw && aiws.size() == 1 && gdbs.size() == 1) aiw = aiws[0];
                std::string text;
                if (!aiw || !ReadEntry(f, *g, text)) continue;
                const std::string name = GdbTrackName(text);
                if (!name.empty())
                    s_index.push_back(Layout{ name, path, *aiw,
                                              static_cast<float>(atof(GdbValue(text, "NormalPitKPH").c_str())),
                                              static_cast<float>(atof(GdbValue(text, "RacePitKPH").c_str())),
                                              static_cast<float>(atof(GdbValue(text, "QualPitKPH").c_str())) });
            }
        }
        CloseHandle(f);
    }

    void Walk(const std::wstring& dir, int depth)
    {
        if (depth > 6) return;
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &fd);
        if (h == INVALID_HANDLE_VALUE) return;
        do
        {
            const std::wstring name = fd.cFileName;
            if (name == L"." || name == L"..") continue;
            const std::wstring full = dir + L"\\" + name;
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) Walk(full, depth + 1);
            else if (name.size() > 4 && _wcsicmp(name.c_str() + name.size() - 4, L".mas") == 0) IndexArchive(full);
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }

    bool GameDir(std::wstring& dir)
    {
        HMODULE self = nullptr;
        if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                reinterpret_cast<LPCWSTR>(&GameDir), &self))
            return false;
        wchar_t path[MAX_PATH];
        if (!GetModuleFileNameW(self, path, MAX_PATH)) return false;
        for (int up = 0; up < 3; ++up)          // <game>\Bin64\Plugins\x.dll
        {
            wchar_t* slash = wcsrchr(path, L'\\');
            if (!slash) return false;
            *slash = 0;
        }
        dir = path;
        return true;
    }

    // ---------------------------------------------------------------- AIW
    // The map follows the middle of the road, not the AI's line (user,
    // 2026-12-03). The raw middle jumps sideways wherever one side widens (pit
    // entry and exit, run-off), which drew kinks (user screenshot): the
    // sideways shift is averaged over +-8 points (+-40 m) and held to 6 m.
    struct Shift { float s, px, pz; };   // metres along the perp, perp in map x/z
    void MiddleOfRoad(std::vector<TrackAiw::Point>& pts, const std::vector<Shift>& sh, bool closed)
    {
        const int n = static_cast<int>(pts.size());
        if (n < 3 || static_cast<int>(sh.size()) != n) return;
        const int w = 8;
        for (int i = 0; i < n; ++i)
        {
            float sum = 0.0f;
            int cnt = 0;
            for (int k = -w; k <= w; ++k)
            {
                int j = i + k;
                if (closed) j = (j % n + n) % n;
                else if (j < 0 || j >= n) continue;
                sum += (std::max)(-6.0f, (std::min)(6.0f, sh[j].s));
                ++cnt;
            }
            const float s = sum / cnt;
            pts[i].x += sh[i].px * s;
            pts[i].z += sh[i].pz * s;
        }
    }

    // The racing loop (branch 0) into 'pts' and 'sector' in file order, the pit
    // lane (branch 1) into 'pit', both road edges into 'road'. Sectors here are
    // the file's 0/1/2 = first/second/third, NOT scoring's mSector (1, 2, 0).
    // A waypoint starts at its wp_pos line; its other lines follow.
    void ParseAiw(const std::string& t, std::vector<TrackAiw::Point>& pts, std::vector<int>& sector,
                  std::vector<TrackAiw::Point>& pit, TrackAiw::Road* road = nullptr)
    {
        std::vector<Shift> loopShift, pitShift;
        TrackAiw::Point cur{};
        float wx = 0.0f, wz = 0.0f, px = 0.0f, pz = 0.0f, wl = 0.0f, wr = 0.0f;
        int curSector = -1, branch = -1;
        bool have = false;
        auto flush = [&]()
        {
            if (!have || curSector < 0 || (branch != 0 && branch != 1)) return;
            // The shift from the AI point to the middle of the road, applied
            // after smoothing (MiddleOfRoad).
            const Shift sh{ (wl > 0.0f || wr > 0.0f) ? (wr - wl) * 0.5f : 0.0f, px, -pz };
            if (branch == 0) { pts.push_back(cur); sector.push_back(curSector); loopShift.push_back(sh); }
            else { pit.push_back(cur); pitShift.push_back(sh); }
            if (road)
                (branch == 0 ? road->loop : road->pit).push_back(TrackAiw::RoadPoint{
                    wx, wz, wx - px * wl, wz - pz * wl, wx + px * wr, wz + pz * wr });
        };
        size_t at = 0;
        while (at < t.size())
        {
            size_t end = t.find('\n', at);
            if (end == std::string::npos) end = t.size();
            const char* l = t.c_str() + at;
            while (*l == ' ' || *l == '\t') ++l;
            if (_strnicmp(l, "wp_pos=(", 8) == 0)
            {
                flush();
                have = false; branch = -1; curSector = -1;
                px = pz = wl = wr = 0.0f;
                float x, y, z;
                if (sscanf_s(l + 8, "%f,%f,%f", &x, &y, &z) == 3)
                {
                    cur = TrackAiw::Point{ x, -z, 0.0f, y };      // TinyPedal's (x, -z), like the recorder
                    wx = x; wz = z;
                    have = true;
                }
            }
            else if (_strnicmp(l, "wp_perp=(", 9) == 0)
            {
                float y;
                if (sscanf_s(l + 9, "%f,%f,%f", &px, &y, &pz) != 3) px = pz = 0.0f;
            }
            else if (_strnicmp(l, "wp_width=(", 10) == 0)
            {
                if (sscanf_s(l + 10, "%f,%f", &wl, &wr) != 2) wl = wr = 0.0f;
            }
            else if (_strnicmp(l, "wp_score=(", 10) == 0)
            {
                int s; float d;
                if (sscanf_s(l + 10, "%d,%f", &s, &d) == 2) { curSector = s; cur.lapDist = d; }
            }
            else if (_strnicmp(l, "wp_branchID=(", 13) == 0)
                branch = atoi(l + 13);
            at = end + 1;
        }
        flush();
        MiddleOfRoad(pts, loopShift, true);
        MiddleOfRoad(pit, pitShift, false);
    }
}

bool TrackAiw::Inflate(const unsigned char* src, size_t n, std::vector<unsigned char>& out, size_t expected)
{
    out.clear();
    if (n < 2 || (src[0] & 0x0F) != 8 || ((src[0] << 8) | src[1]) % 31 != 0 || (src[1] & 0x20)) return false;
    out.reserve(expected);
    Bits b{ src + 2, n - 2 };
    return RawInflate(b, out, expected ? expected : SIZE_MAX) && (expected == 0 || out.size() == expected);
}

bool TrackAiw::Load(const char* trackName, double gameLapDist, std::vector<Point>& out, int& s1, int& s2,
                    std::vector<Point>* pitOut)
{
    out.clear();
    if (pitOut) pitOut->clear();
    s1 = s2 = -1;
    if (!trackName || !trackName[0]) return false;
    AcquireSRWLockExclusive(&s_lock);
    struct Unlock { ~Unlock() { ReleaseSRWLockExclusive(&s_lock); } } unlock;
    // A track installed while the game runs (a server download) is not in
    // the list made at the first track (Knockhill, 2026-12-19): a name not in
    // it makes the folders be read again, once per name.
    static std::string s_rescanned;
    bool known = false;
    for (const Layout& l : s_index) if (_stricmp(l.track.c_str(), trackName) == 0) { known = true; break; }
    if (!s_indexed || (!known && _stricmp(s_rescanned.c_str(), trackName) != 0))
    {
        if (s_indexed) s_rescanned = trackName;
        s_indexed = true;
        s_index.clear();
        std::wstring dir;
        const ULONGLONG t0 = GetTickCount64();
        if (GameDir(dir)) Walk(dir + L"\\Installed\\Locations", 0);
        Log::Write("TrackAiw: %d track layouts with an AI path found in %llu ms",
                   static_cast<int>(s_index.size()), GetTickCount64() - t0);
    }
    double bestErr = 1e18;
    std::shared_ptr<Road> bestRoad;
    for (const Layout& l : s_index)
    {
        if (_stricmp(l.track.c_str(), trackName) != 0) continue;
        HANDLE f = CreateFileW(l.mas.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                               nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (f == INVALID_HANDLE_VALUE) continue;
        std::string text;
        const bool read = ReadEntry(f, l.aiw, text);
        CloseHandle(f);
        if (!read) { Log::Write("TrackAiw: could not read %s from '%ls'", l.aiw.name.c_str(), l.mas.c_str()); continue; }
        std::vector<Point> pts, pit;
        std::vector<int> sector;
        auto road = std::make_shared<Road>();
        strncpy_s(road->track, trackName, _TRUNCATE);
        road->normalPitKph = l.normalKph;
        road->racePitKph = l.raceKph;
        road->qualPitKph = l.qualKph;
        ParseAiw(text, pts, sector, pit, road.get());
        if (pts.size() < 20) continue;
        float maxD = 0.0f;
        for (const Point& p : pts) maxD = (std::max)(maxD, p.lapDist);
        // Same name, other lap length: another version of the track. Over 5 %
        // off is refused, so a wrong map is never drawn; TrackMap then falls
        // back to a recorded one.
        const double err = gameLapDist > 0.0 ? fabs(maxD - gameLapDist) : 0.0;
        if (gameLapDist > 0.0 && err > 0.05 * gameLapDist)
        {
            Log::Write("TrackAiw: '%s' in '%ls' is a %.0f m lap, the game's is %.0f m -- not this layout",
                       trackName, l.mas.c_str(), maxD, gameLapDist);
            continue;
        }
        if (err >= bestErr) continue;
        bestErr = err;
        bestRoad = road;
        out.swap(pts);
        if (pitOut) pitOut->swap(pit);
        s1 = s2 = -1;
        const int n = static_cast<int>(sector.size());
        for (int i = 0; i < n; ++i)
        {
            const int prev = sector[(i + n - 1) % n];
            if (sector[i] == 1 && prev != 1) s1 = i;
            if (sector[i] == 2 && prev != 2) s2 = i;
        }
        Log::Write("TrackAiw: '%s' from %s in '%ls' -- %d points, lap %.0f m (game %.0f m), pit lane %d points",
                   trackName, l.aiw.name.c_str(), l.mas.c_str(), n, maxD, gameLapDist,
                   pitOut ? static_cast<int>(pitOut->size()) : -1);
    }
    AcquireSRWLockExclusive(&s_roadLock);
    s_road = out.empty() ? nullptr : bestRoad;
    ReleaseSRWLockExclusive(&s_roadLock);
    return !out.empty();
}

void TrackAiw::SetSession(long session)
{
    s_session.store(session, std::memory_order_relaxed);
}

void TrackAiw::SetTrack(const char* trackName)
{
    char name[64];
    strncpy_s(name, trackName ? trackName : "", _TRUNCATE);
    if (strcmp(name, s_track) == 0) return;   // only this thread writes it
    AcquireSRWLockExclusive(&s_roadLock);
    strcpy_s(s_track, name);
    ReleaseSRWLockExclusive(&s_roadLock);
}

double TrackAiw::PitLimitKmh()
{
    const std::shared_ptr<const Road> r = CurrentRoad();
    if (!r) return 0.0;
    const long s = s_session.load(std::memory_order_relaxed);
    float kph = 0.0f;
    if (s >= 10 && s <= 13) kph = r->racePitKph;
    else if (s >= 5 && s <= 8) kph = r->qualPitKph;
    if (kph < 10.0f) kph = r->normalPitKph;
    return kph >= 10.0f && kph < 400.0f ? kph : 0.0;
}

std::shared_ptr<const TrackAiw::Road> TrackAiw::CurrentRoad()
{
    AcquireSRWLockShared(&s_roadLock);
    std::shared_ptr<const Road> r;
    if (s_road && strcmp(s_road->track, s_track) == 0) r = s_road;
    ReleaseSRWLockShared(&s_roadLock);
    return r;
}

bool TrackAiw::ReadMasTable(void* file, std::vector<MasEntry>& out)
{
    out.clear();
    std::vector<MasFile> files;
    if (!ReadTable(static_cast<HANDLE>(file), files)) return false;
    out.reserve(files.size());
    for (const MasFile& m : files) out.push_back(MasEntry{ m.name, m.offset, m.csize, m.usize });
    return true;
}

bool TrackAiw::ReadMasEntry(void* file, const MasEntry& e, std::string& out)
{
    return ReadEntry(static_cast<HANDLE>(file), MasFile{ e.name, e.offset, e.csize, e.usize }, out);
}

bool TrackAiw::GameFolder(std::wstring& dir)
{
    return GameDir(dir);
}
