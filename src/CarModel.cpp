// Car sizes and outlines from the cars' own files: see CarModel.h. In order:
// the slot table shared between threads, the index of installed cars, the .gen
// (mesh list) and .gmt (mesh) readers, and the outline builder.
#include "CarModel.h"
#include "TrackAiw.h"
#include "EcoThread.h"
#include "PinModule.h"
#include "Log.h"
#include <Windows.h>
#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <map>
#include <string>
#include <vector>

namespace
{
    using TrackAiw::MasEntry;
    using CarModel::Shape;

    // ------------------------------------------------------------ slots
    // Written only by the scoring thread (Lookup) up to g_published; the
    // worker reads names below g_published and fills shapes; state is
    // released after a shape is complete, so Get() sees whole shapes only.
    enum : int { kEmpty = 0, kPending = 1, kReady = 2, kFailed = 3 };
    const int kSlots = 256;
    struct Slot { char name[64]; std::atomic<int> state; Shape shape; };
    Slot g_slots[kSlots];
    std::atomic<int> g_published{ 0 };

    HANDLE g_thread = nullptr;
    std::atomic<bool> g_running{ false };
    std::atomic<bool> g_stop{ false };

    // ------------------------------------------------------------ text
    std::string Trim(const std::string& s)
    {
        size_t a = 0, b = s.size();
        while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '"')) ++a;
        while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '"')) --b;
        return s.substr(a, b - a);
    }
    bool EndsWithI(const std::string& s, const char* ext)
    {
        const size_t n = strlen(ext);
        return s.size() >= n && _stricmp(s.c_str() + s.size() - n, ext) == 0;
    }
    std::string BaseName(const std::string& p)
    {
        const size_t a = p.find_last_of("\\/");
        return a == std::string::npos ? p : p.substr(a + 1);
    }
    std::wstring DirOf(const std::wstring& p)
    {
        const size_t a = p.find_last_of(L"\\/");
        return a == std::wstring::npos ? std::wstring() : p.substr(0, a);
    }
    // "Key=Value // comment" lines: the value of the first matching key.
    std::string Value(const std::string& text, const char* key)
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

    // ------------------------------------------------------------ index
    // Worker thread only, like everything down to WorkerProc. Built once per
    // run (about 1 s for 114 cars).
    struct Archive { std::wstring path; std::vector<MasEntry> files; ULONGLONG time; };
    struct Veh { std::string desc, gen, genString; size_t root; std::wstring dir; ULONGLONG time; };
    std::vector<std::vector<Archive>> g_roots;   // per car folder under Installed\Vehicles
    std::vector<Veh> g_vehs;
    bool g_indexed = false;
    std::map<std::string, std::pair<bool, Shape>> g_cache;   // "<root>|<gen>|<GenString>" -> shape
    ULONGLONG g_stamp = 0;                                   // CarFolderStamp when the index was made

    ULONGLONG FileTime(const WIN32_FIND_DATAW& fd)
    {
        return (static_cast<ULONGLONG>(fd.ftLastWriteTime.dwHighDateTime) << 32) | fd.ftLastWriteTime.dwLowDateTime;
    }

    HANDLE OpenRead(const std::wstring& path)
    {
        return CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    }

    void IndexArchive(const std::wstring& path, ULONGLONG time, size_t root)
    {
        HANDLE f = OpenRead(path);
        if (f == INVALID_HANDLE_VALUE) return;
        try   // a damaged archive is left out, the rest still get indexed
        {
        Archive a{ path, {}, time };
        if (TrackAiw::ReadMasTable(f, a.files))
        {
            for (const MasEntry& e : a.files)
            {
                if (!EndsWithI(e.name, ".veh") || e.usize > (1u << 20)) continue;
                std::string text;
                if (!TrackAiw::ReadMasEntry(f, e, text)) continue;
                Veh v{ Value(text, "Description"), BaseName(Value(text, "Graphics")), Value(text, "GenString"),
                       root, DirOf(path), time };
                if (!v.desc.empty() && !v.gen.empty()) g_vehs.push_back(v);
            }
            g_roots[root].push_back(std::move(a));
        }
        }
        catch (...) { Log::Write("CarModel: could not read '%ls'", path.c_str()); }
        CloseHandle(f);
    }

    void WalkCar(const std::wstring& dir, size_t root, int depth)
    {
        if (depth > 4 || g_stop.load()) return;
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &fd);
        if (h == INVALID_HANDLE_VALUE) return;
        do
        {
            const std::wstring name = fd.cFileName;
            if (name == L"." || name == L"..") continue;
            const std::wstring full = dir + L"\\" + name;
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) WalkCar(full, root, depth + 1);
            else if (name.size() > 4 && _wcsicmp(name.c_str() + name.size() - 4, L".mas") == 0)
                IndexArchive(full, FileTime(fd), root);
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }

    // Changes when a car or a car version is added, removed or updated: the
    // write times of the car folders and their version folders. A few
    // hundredths of a second for 114 cars, no archive is opened.
    ULONGLONG CarFolderStamp()
    {
        std::wstring game;
        if (!TrackAiw::GameFolder(game)) return 0;
        const std::wstring vehicles = game + L"\\Installed\\Vehicles";
        ULONGLONG stamp = 1;
        WIN32_FIND_DATAW fd, vd;
        HANDLE h = FindFirstFileW((vehicles + L"\\*").c_str(), &fd);
        if (h == INVALID_HANDLE_VALUE) return 0;
        do
        {
            const std::wstring name = fd.cFileName;
            if (name == L"." || name == L".." || !(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
            stamp = stamp * 31 + FileTime(fd);
            HANDLE v = FindFirstFileW((vehicles + L"\\" + name + L"\\*").c_str(), &vd);
            if (v == INVALID_HANDLE_VALUE) continue;
            do
            {
                if (vd.cFileName[0] != L'.' && (vd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) stamp = stamp * 31 + FileTime(vd);
            } while (FindNextFileW(v, &vd));
            FindClose(v);
        } while (FindNextFileW(h, &fd) && !g_stop.load());
        FindClose(h);
        return stamp;
    }

    void BuildIndex()
    {
        g_indexed = true;
        g_stamp = CarFolderStamp();   // before reading: a car added meanwhile counts as new
        g_roots.clear();
        g_vehs.clear();
        g_cache.clear();              // its keys hold folder numbers of the old index
        std::wstring game;
        if (!TrackAiw::GameFolder(game)) { Log::Write("CarModel: game folder not found"); return; }
        const ULONGLONG t0 = GetTickCount64();
        const std::wstring vehicles = game + L"\\Installed\\Vehicles";
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileW((vehicles + L"\\*").c_str(), &fd);
        if (h == INVALID_HANDLE_VALUE) return;
        do
        {
            const std::wstring name = fd.cFileName;
            if (name == L"." || name == L".." || !(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
            g_roots.emplace_back();
            WalkCar(vehicles + L"\\" + name, g_roots.size() - 1, 0);
        } while (FindNextFileW(h, &fd) && !g_stop.load());
        FindClose(h);
        Log::Write("CarModel: %d cars, %d .veh files indexed in %llu ms",
                   static_cast<int>(g_roots.size()), static_cast<int>(g_vehs.size()), GetTickCount64() - t0);
    }

    // A file of a car folder, preferring the archive folder the .veh came
    // from, then the newest archive.
    bool FindFile(size_t root, const std::string& name, const std::wstring& preferDir,
                  const Archive*& outArc, const MasEntry*& outEntry)
    {
        outArc = nullptr; outEntry = nullptr;
        int bestRank = -1; ULONGLONG bestTime = 0;
        for (const Archive& a : g_roots[root])
            for (const MasEntry& e : a.files)
            {
                if (_stricmp(BaseName(e.name).c_str(), name.c_str()) != 0) continue;
                const int rank = _wcsicmp(DirOf(a.path).c_str(), preferDir.c_str()) == 0 ? 1 : 0;
                if (rank > bestRank || (rank == bestRank && a.time > bestTime))
                { bestRank = rank; bestTime = a.time; outArc = &a; outEntry = &e; }
            }
        return outEntry != nullptr;
    }

    bool ReadCarFile(size_t root, const std::string& name, const std::wstring& preferDir, std::string& out)
    {
        const Archive* a; const MasEntry* e;
        if (!FindFile(root, name, preferDir, a, e) || e->usize > (48u << 20)) return false;
        HANDLE f = OpenRead(a->path);
        if (f == INVALID_HANDLE_VALUE) return false;
        const bool ok = TrackAiw::ReadMasEntry(f, *e, out);
        CloseHandle(f);
        return ok;
    }

    // ------------------------------------------------------------ .gen
    // A .gen mesh name with its "<123456>" part filled in from the .veh's
    // GenString (digit n = the n-th character); empty if it cannot be.
    std::string FillGenString(const std::string& mesh, const std::string& genString)
    {
        std::string out;
        for (size_t i = 0; i < mesh.size(); ++i)
        {
            if (mesh[i] != '<') { out += mesh[i]; continue; }
            const size_t close = mesh.find('>', i);
            if (close == std::string::npos) return std::string();
            for (size_t k = i + 1; k < close; ++k)
            {
                const int d = mesh[k] - '0';
                if (d < 1 || d > 9) return std::string();          // "<ID>" and the like
                if (static_cast<size_t>(d) <= genString.size()) out += genString[d - 1];
            }
            i = close;
        }
        return out;
    }

    // The meshes of a top-level instance block: the first block for the car
    // body ('instance' null), or the named one (e.g. "LFTIRE"). Only meshes
    // shown from LOD distance 0 (the detailed ones; lower LODs repeat them).
    // 'coll', when given, also gets the ones marked CollTarget=True.
    std::vector<std::string> GenMeshes(const std::string& gen, const char* instance, const std::string& genString,
                                       std::vector<std::string>* coll = nullptr)
    {
        std::vector<std::string> out;
        int depth = 0, blockDepth = -1;
        bool armed = false;
        size_t at = 0;
        while (at < gen.size())
        {
            size_t end = gen.find('\n', at);
            if (end == std::string::npos) end = gen.size();
            std::string line = gen.substr(at, end - at);
            at = end + 1;
            const size_t c = line.find("//");
            if (c != std::string::npos) line.resize(c);
            const std::string t = Trim(line);
            if (_strnicmp(t.c_str(), "Instance=", 9) == 0 && blockDepth < 0)
            {
                const std::string n = Trim(t.substr(9));
                armed = instance ? _stricmp(n.c_str(), instance) == 0 : true;
            }
            for (char ch : line)
            {
                if (ch == '{')
                {
                    ++depth;
                    if (armed && blockDepth < 0) { blockDepth = depth; armed = false; }
                }
                else if (ch == '}')
                {
                    if (depth == blockDepth) return out;
                    --depth;
                }
            }
            if (depth != blockDepth || blockDepth < 0) continue;
            const size_t m = line.find("MeshFile=");
            if (m == std::string::npos) continue;
            size_t s = m + 9, e = s;
            while (e < line.size() && line[e] != ' ' && line[e] != '\t' && line[e] != '\r') ++e;
            const std::string mesh = FillGenString(Trim(line.substr(s, e - s)), genString);
            if (mesh.empty()) continue;
            const size_t lod = line.find("LODIn=(");
            if (lod != std::string::npos && atof(line.c_str() + lod + 7) > 0.01) continue;
            bool dup = false;
            for (const std::string& o : out) dup = dup || _stricmp(o.c_str(), mesh.c_str()) == 0;
            if (!dup && out.size() < 48) out.push_back(mesh);
            std::string low = line;
            for (char& ch : low) ch = static_cast<char>(tolower(static_cast<unsigned char>(ch)));
            if (coll && !dup && low.find("colltarget=true") != std::string::npos) coll->push_back(mesh);
        }
        return out;
    }

    // ------------------------------------------------------------ .gmt
    struct Box { float x0, x1, y0, y1, z0, z1; };
    uint32_t U32(const std::string& b, size_t o) { uint32_t v; memcpy(&v, b.data() + o, 4); return v; }
    float F32(const std::string& b, size_t o) { float v; memcpy(&v, b.data() + o, 4); return v; }

    // The mesh's box from its header: 8 corners of 3 floats from byte 8 on.
    // Anything beyond 20 m is not a car part, or not this format.
    bool HeaderBox(const std::string& b, Box& box)
    {
        if (b.size() < 104) return false;
        box = Box{ 1e9f, -1e9f, 1e9f, -1e9f, 1e9f, -1e9f };
        for (int i = 0; i < 8; ++i)
        {
            const float x = F32(b, 8 + i * 12), y = F32(b, 12 + i * 12), z = F32(b, 16 + i * 12);
            if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z) ||
                fabsf(x) > 20.0f || fabsf(y) > 20.0f || fabsf(z) > 20.0f) return false;
            box.x0 = (std::min)(box.x0, x); box.x1 = (std::max)(box.x1, x);
            box.y0 = (std::min)(box.y0, y); box.y1 = (std::max)(box.y1, y);
            box.z0 = (std::min)(box.z0, z); box.z1 = (std::max)(box.z1, z);
        }
        return box.x1 > box.x0 && box.z1 > box.z0;
    }

    // Every vertex position (x, z pairs appended to 'xz'): runs of records
    // whose first word counts up by one and whose next three floats lie in
    // the mesh's own box. Found by scanning, since the layout around them
    // differs between meshes. The record size is tried from a list, the usual
    // 32 first; four records in a row must fit, or chance hits get in.
    void Vertices(const std::string& b, const Box& box, std::vector<float>& xz)
    {
        const float m = 0.02f;
        const size_t n = b.size();
        auto inBox = [&](size_t o)
        {
            const float x = F32(b, o), y = F32(b, o + 4), z = F32(b, o + 8);
            return x >= box.x0 - m && x <= box.x1 + m && y >= box.y0 - m && y <= box.y1 + m &&
                   z >= box.z0 - m && z <= box.z1 + m;
        };
        static const size_t kStrides[] = { 32, 36, 40, 44, 48, 52, 56, 60, 64, 28, 24 };
        size_t o = 104;
        while (o + 4 * 64 + 16 <= n)
        {
            const uint32_t a = U32(b, o);
            size_t step = 1;
            if (a < 2000000u)
            {
                for (size_t s : kStrides)
                {
                    if (U32(b, o + s) != a + 1 || U32(b, o + 2 * s) != a + 2 || U32(b, o + 3 * s) != a + 3) continue;
                    if (!inBox(o + 4) || !inBox(o + 4 + s) || !inBox(o + 4 + 2 * s) || !inBox(o + 4 + 3 * s)) continue;
                    size_t k = 0;
                    while (o + k * s + 16 <= n && U32(b, o + k * s) == a + k && inBox(o + 4 + k * s))
                    {
                        xz.push_back(F32(b, o + 4 + k * s));
                        xz.push_back(F32(b, o + 12 + k * s));
                        ++k;
                    }
                    step = k * s;
                    break;
                }
            }
            o += step;
        }
    }

    // ------------------------------------------------------------ shape
    // The outline of a detailed mesh: the smallest and largest x in each
    // slice between z0 (nose) and z1 (tail).
    void FillStations(Shape& s, float z0, float z1, const std::vector<float>& xz, const Box& all)
    {
        const int K = Shape::kStations - 1;            // slices between stations
        float sl[Shape::kStations], sr[Shape::kStations];
        bool have[Shape::kStations] = {};
        const float dz = (z1 - z0) / K;
        for (size_t i = 0; i + 1 < xz.size(); i += 2)
        {
            int k = static_cast<int>((xz[i + 1] - z0) / dz);
            k = k < 0 ? 0 : (k >= K ? K - 1 : k);
            if (!have[k]) { sl[k] = sr[k] = xz[i]; have[k] = true; }
            sl[k] = (std::min)(sl[k], xz[i]);
            sr[k] = (std::max)(sr[k], xz[i]);
        }
        // Empty slices (a low-poly collision hull has points only at its
        // corners) are joined straight across from the filled ones either
        // side; past the last filled one they copy it; none at all = the box.
        for (int k = 0; k < K; ++k)
        {
            if (have[k]) continue;
            int lo = k - 1, hi = k + 1;
            while (lo >= 0 && !have[lo]) --lo;
            while (hi < K && !have[hi]) ++hi;
            if (lo < 0 && hi >= K) { sl[k] = all.x0; sr[k] = all.x1; }
            else if (lo < 0) { sl[k] = sl[hi]; sr[k] = sr[hi]; }
            else if (hi >= K) { sl[k] = sl[lo]; sr[k] = sr[lo]; }
            else
            {
                const float f = static_cast<float>(k - lo) / (hi - lo);
                sl[k] = sl[lo] + (sl[hi] - sl[lo]) * f;
                sr[k] = sr[lo] + (sr[hi] - sr[lo]) * f;
            }
        }
        // A station takes the widest of the slices beside it and one more
        // either side, which also closes small notches where a detailed
        // mesh happens to have no vertex near its edge.
        for (int j = 0; j <= K; ++j)
        {
            s.z[j] = z0 + j * dz;
            s.xl[j] = 1e9f; s.xr[j] = -1e9f;
            for (int k = j - 2; k <= j + 1; ++k)
            {
                if (k < 0 || k >= K) continue;
                s.xl[j] = (std::min)(s.xl[j], sl[k]);
                s.xr[j] = (std::max)(s.xr[j], sr[k]);
            }
        }
    }

    // The outline of a sparse point set (a collision hull: a few dozen
    // corners) as its convex hull from above, sampled at each station.
    void FillStationsHull(Shape& s, float z0, float z1, const std::vector<float>& xz)
    {
        struct P { float x, z; };
        std::vector<P> pts;
        for (size_t i = 0; i + 1 < xz.size(); i += 2) pts.push_back(P{ xz[i], xz[i + 1] });
        std::sort(pts.begin(), pts.end(), [](const P& a, const P& b) { return a.z < b.z || (a.z == b.z && a.x < b.x); });
        auto cross = [](const P& o, const P& a, const P& b) { return (a.z - o.z) * (b.x - o.x) - (a.x - o.x) * (b.z - o.z); };
        std::vector<P> h(2 * pts.size());
        size_t k = 0;
        for (size_t i = 0; i < pts.size(); ++i)                              // monotone chain
        {
            while (k >= 2 && cross(h[k - 2], h[k - 1], pts[i]) <= 0) --k;
            h[k++] = pts[i];
        }
        for (size_t i = pts.size() - 1, t = k + 1; i > 0; --i)
        {
            while (k >= t && cross(h[k - 2], h[k - 1], pts[i - 1]) <= 0) --k;
            h[k++] = pts[i - 1];
        }
        h.resize(k > 1 ? k - 1 : k);
        const int K = Shape::kStations - 1;
        for (int j = 0; j <= K; ++j)
        {
            // Just inside the ends, so the first and last stations still cut the hull.
            const float z = z0 + (z1 - z0) * (0.002f + 0.996f * j / K);
            float lo = 1e9f, hi = -1e9f;
            for (size_t i = 0; i < h.size(); ++i)
            {
                const P& a = h[i];
                const P& b = h[(i + 1) % h.size()];
                if ((a.z - z) * (b.z - z) > 0.0f) continue;
                const float x = fabsf(b.z - a.z) < 1e-6f ? (std::min)(a.x, b.x) : a.x + (b.x - a.x) * (z - a.z) / (b.z - a.z);
                const float x2 = fabsf(b.z - a.z) < 1e-6f ? (std::max)(a.x, b.x) : x;
                lo = (std::min)(lo, x); hi = (std::max)(hi, x2);
            }
            if (lo > hi) lo = hi = 0.0f;
            s.z[j] = z0 + (z1 - z0) * j / K;
            s.xl[j] = lo;
            s.xr[j] = hi;
        }
    }

    bool BuildShape(size_t root, const std::string& gen, const std::string& genString, const std::wstring& dir,
                    Shape& out)
    {
        // The meshes the .gen lists for the car itself. Where the .gen cannot
        // be read (some cars pack it while their meshes stay readable), every
        // "body" and "wing" mesh of the car folder instead -- all of them,
        // since a body can be split over several (the 962C's rear half).
        //
        // A mesh the .gen marks CollTarget=True is the car's own collision
        // hull -- what rF2 uses for contact -- so where
        // one reads, it alone gives the size and outline (the TS050's is
        // exactly 4.60 x 1.80 m, its bodywork meshes run long).
        std::string genText;
        std::vector<std::string> meshes, coll;
        if (ReadCarFile(root, gen, dir, genText)) meshes = GenMeshes(genText, nullptr, genString, &coll);
        bool collision = false;
        if (!coll.empty())
        {
            int ok = 0;
            for (const std::string& m : coll) { std::string b; Box bx; ok += ReadCarFile(root, m, dir, b) && HeaderBox(b, bx); }
            if (ok) { meshes = coll; collision = true; }
        }
        Box all{ 1e9f, -1e9f, 1e9f, -1e9f, 1e9f, -1e9f };
        std::vector<float> xz;
        int read = 0;
        for (int pass = 0; pass < 2 && !read; ++pass)
        {
            if (pass == 1)
            {
                meshes.clear();
                for (const Archive& a : g_roots[root])
                    for (const MasEntry& e : a.files)
                    {
                        std::string low = BaseName(e.name);
                        for (char& ch : low) ch = static_cast<char>(tolower(static_cast<unsigned char>(ch)));
                        if (!EndsWithI(low, ".gmt") || (low.find("body") == std::string::npos && low.find("wing") == std::string::npos))
                            continue;
                        bool dup = false;
                        for (const std::string& o : meshes) dup = dup || _stricmp(o.c_str(), low.c_str()) == 0;
                        if (!dup && meshes.size() < 40) meshes.push_back(low);
                    }
            }
            for (const std::string& mesh : meshes)
            {
                if (g_stop.load()) return false;
                std::string b;
                Box box;
                if (!ReadCarFile(root, mesh, dir, b) || !HeaderBox(b, box)) continue;
                // A part far off the car or bigger than any car (a spinning
                // wheel blur stretched by its animation, a pit board) is left out.
                if (box.z1 - box.z0 > 7.0f || box.x1 - box.x0 > 3.0f ||
                    fabsf(box.z0 + box.z1) > 6.0f || fabsf(box.x0 + box.x1) > 3.0f) continue;
                all.x0 = (std::min)(all.x0, box.x0); all.x1 = (std::max)(all.x1, box.x1);
                all.y0 = (std::min)(all.y0, box.y0); all.y1 = (std::max)(all.y1, box.y1);
                all.z0 = (std::min)(all.z0, box.z0); all.z1 = (std::max)(all.z1, box.z1);
                Vertices(b, box, xz);
                ++read;
            }
            if (!read) collision = false;
        }
        const float L = all.z1 - all.z0, W = all.x1 - all.x0;
        if (!read || L < 2.0f || L > 7.0f || W < 0.6f || W > 3.0f)
        {
            Log::Write("CarModel: '%s': %d of %d meshes read, box %.2f x %.2f m -- not used",
                       gen.c_str(), read, static_cast<int>(meshes.size()), read ? L : 0.0f, read ? W : 0.0f);
            return false;
        }
        out.fromVertices = xz.size() >= 16;            // 8 points: a collision hull can be that simple
        if (!out.fromVertices) xz.clear();
        // Under 2000 points the slices are too thinly filled and the outline
        // zig-zags, so those take the convex hull.
        if (out.fromVertices && xz.size() < 2 * 2000) FillStationsHull(out, all.z0, all.z1, xz);
        else FillStations(out, all.z0, all.z1, xz, all);

        // Open-wheelers: the wheels are separate, placed by the physics, so
        // they are added from the tyre mesh's size at typical axle positions
        // (axles 18% of the length in from each end, outer tyre edge 60% of
        // a tyre width past the bodywork -- checked against the Tatuus F3).
        if (W < 1.6f && L > 3.0f)
        {
            float tw = 0.26f, tr = 0.30f;
            const std::vector<std::string> tyre = GenMeshes(genText, "LFTIRE", genString);
            std::string b; Box tb;
            if (!tyre.empty() && ReadCarFile(root, tyre[0], dir, b) && HeaderBox(b, tb) &&
                tb.x1 - tb.x0 > 0.1f && tb.x1 - tb.x0 < 0.6f && tb.y1 - tb.y0 > 0.3f && tb.y1 - tb.y0 < 1.0f)
            { tw = tb.x1 - tb.x0; tr = (tb.y1 - tb.y0) * 0.5f; }
            const float outer = (std::max)(-all.x0, all.x1) + 0.6f * tw;
            const float axles[2] = { all.z0 + 0.18f * L, all.z1 - 0.18f * L };
            for (float az : axles)
                for (int j = 0; j < Shape::kStations; ++j)
                    if (out.z[j] >= az - tr && out.z[j] <= az + tr)
                    { out.xl[j] = (std::min)(out.xl[j], -outer); out.xr[j] = (std::max)(out.xr[j], outer); }
        }
        float hw = 0.0f;
        for (int j = 0; j < Shape::kStations; ++j) hw = (std::max)(hw, (std::max)(-out.xl[j], out.xr[j]));
        out.halfWidth = hw;
        out.halfLength = (std::max)(-all.z0, all.z1);
        Log::Write("CarModel: '%s' -- %d %s meshes, %d vertices, %.2f m long, %.2f m wide%s",
                   gen.c_str(), read, collision ? "collision" : "body", static_cast<int>(xz.size() / 2), L, hw * 2.0f,
                   out.fromVertices ? "" : " (box only)");
        return true;
    }

    // Car name to shape, through the cache. The cache key leaves out the
    // GenString, so two liveries of one .gen with different body parts share
    // the shape of the first one read.
    bool Resolve(const char* name, Shape& out)
    {
        if (!g_indexed) BuildIndex();
        const Veh* best = nullptr;
        auto find = [&]()
        {
            best = nullptr;
            for (const Veh& v : g_vehs)
                if (_stricmp(v.desc.c_str(), name) == 0 && (!best || v.time > best->time)) best = &v;
        };
        find();
        // Unknown: downloaded since the index was made? Only read again if
        // the folders did change, so a grid of unknown cars costs little.
        if (!best && CarFolderStamp() != g_stamp) { BuildIndex(); find(); }
        if (!best) { Log::Write("CarModel: no .veh with Description \"%s\"", name); return false; }
        char key[16];
        sprintf_s(key, "%zu|", best->root);
        const std::string k = std::string(key) + best->gen + "|" + best->genString;
        auto it = g_cache.find(k);
        if (it == g_cache.end())
        {
            Shape s{};
            const bool ok = BuildShape(best->root, best->gen, best->genString, best->dir, s);
            it = g_cache.emplace(k, std::make_pair(ok, s)).first;
        }
        if (it->second.first) out = it->second.second;
        return it->second.first;
    }

    DWORD WINAPI WorkerProc(void*)
    {
        for (;;)
        {
            bool did = false;
            const int n = g_published.load(std::memory_order_acquire);
            for (int i = 0; i < n && !g_stop.load(); ++i)
            {
                if (g_slots[i].state.load(std::memory_order_acquire) != kPending) continue;
                did = true;
                // An exception must not leave the thread: it would end the game.
                bool ok = false;
                try { ok = Resolve(g_slots[i].name, g_slots[i].shape); }
                catch (...) { Log::Write("CarModel: '%s' could not be read", g_slots[i].name); }
                g_slots[i].state.store(ok ? kReady : kFailed, std::memory_order_release);
            }
            if (g_stop.load()) break;
            if (did) continue;
            g_running.store(false);
            // A car queued between the scan and the line above would be
            // left waiting: look once more, and carry on if one is.
            bool more = false;
            const int n2 = g_published.load(std::memory_order_acquire);
            for (int i = 0; i < n2; ++i) more = more || g_slots[i].state.load() == kPending;
            bool expected = false;
            if (!more || !g_running.compare_exchange_strong(expected, true)) break;
        }
        return 0;
    }
}

int CarModel::Lookup(const char* vehicleName)
{
    if (!vehicleName || !vehicleName[0]) return -1;
    const int n = g_published.load(std::memory_order_relaxed);
    for (int i = 0; i < n; ++i)
        if (_stricmp(g_slots[i].name, vehicleName) == 0) return i;
    if (n >= kSlots) return -1;
    strncpy_s(g_slots[n].name, vehicleName, _TRUNCATE);
    g_slots[n].state.store(kPending, std::memory_order_relaxed);
    g_published.store(n + 1, std::memory_order_release);
    bool expected = false;
    if (!g_stop.load() && g_running.compare_exchange_strong(expected, true))
    {
        if (g_thread) CloseHandle(g_thread);
        g_thread = CreateThread(nullptr, 0, WorkerProc, nullptr, 0, nullptr);
        if (g_thread) MakeThreadEfficient(g_thread);
        else g_running.store(false);
    }
    return n;
}

const CarModel::Shape* CarModel::Get(int slot)
{
    if (slot < 0 || slot >= kSlots || slot >= g_published.load(std::memory_order_acquire)) return nullptr;
    return g_slots[slot].state.load(std::memory_order_acquire) == kReady ? &g_slots[slot].shape : nullptr;
}

void CarModel::Generic(int kind, float halfWidth, float halfLength, Shape& out)
{
    // Half-width as a fraction of the widest point, nose to tail, 11 points.
    static const float kProfiles[3][11] = {
        { 0.72f, 0.92f, 0.98f, 1.00f, 0.96f, 0.92f, 0.94f, 1.00f, 1.00f, 0.96f, 0.86f },   // closed car
        { 0.76f, 0.95f, 1.00f, 0.90f, 0.78f, 0.72f, 0.78f, 0.95f, 1.00f, 0.98f, 0.90f },   // prototype
        { 0.80f, 0.80f, 1.00f, 1.00f, 0.38f, 0.55f, 0.55f, 1.00f, 1.00f, 0.55f, 0.55f },   // open-wheel
    };
    const float* p = kProfiles[kind < 0 || kind > 2 ? 0 : kind];
    for (int j = 0; j < Shape::kStations; ++j)
    {
        const float t = static_cast<float>(j) / (Shape::kStations - 1);
        const float f = t * 10.0f;
        const int i = (std::min)(9, static_cast<int>(f));
        const float w = (p[i] + (p[i + 1] - p[i]) * (f - i)) * halfWidth;
        out.z[j] = -halfLength + 2.0f * halfLength * t;
        out.xl[j] = -w;
        out.xr[j] = w;
    }
    out.halfWidth = halfWidth;
    out.halfLength = halfLength;
    out.fromVertices = false;
}

void CarModel::Init()
{
    if (g_thread) return;   // the old worker never ended: no second one beside it
    g_stop.store(false);
    g_running.store(false);
}

void CarModel::Shutdown()
{
    g_stop.store(true);
    if (g_thread)
    {
        if (!WaitOrPin(g_thread, 3000, "CarModel")) return;
        CloseHandle(g_thread);
        g_thread = nullptr;
    }
}
