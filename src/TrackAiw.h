#pragma once
#include <memory>
#include <string>
#include <vector>

// The circuit's own AI path, read straight from the track's .mas archive, as
// a track map: exact from the first second, nothing to record.
//
// rF2 tracks keep, per layout, a .gdb (with "TrackName = ...", the name
// scoring reports) and a .aiw (plain text: one [Waypoint] per few metres,
// with wp_pos = world x,y,z, wp_score = sector, lap distance, wp_branchID 0 =
// the racing loop, 1 = the pit lane). Both sit inside .mas archives under
// Installed\Locations. A MAS 2.90 archive's file table is XOR-scrambled and
// its files usually zlib-compressed; the table decode is a port of
// MAS2Reader.cs (github.com/nlhans/MAS2Extract; mas2_extract.py in
// hudmod\tools does the same), and the inflate is our own (RFC 1950/1951).
//
// Slow (reads the archive headers of every installed track the first time,
// 0.3-0.5 s): call Load from a worker thread only (TrackMap's map job does).
// So the road and the pit limits below exist only while the track map is on.
namespace TrackAiw
{
    // In MAP axes: z is the world's z negated (TinyPedal's maps do the same).
    // Metres; y = height.
    struct Point { float x, z, lapDist, y; };

    // The racing loop of the layout scoring calls 'trackName', in waypoint
    // order. Where several layouts share the name (track versions, mods), the
    // one whose lap is closest to 'gameLapDist' (ScoringInfoV01::mLapDist; 0
    // = unknown) is taken. s1/s2: first point of sector 2 and 3, -1 = none.
    // False if no installed track has it, or its AIW does not read.
    // The points follow the middle of the road, not the AI's line.
    // 'pit', when given, gets the pit lane (branch 1) in order, entry to exit;
    // its lap distances are on the same scale (they run on past the line).
    bool Load(const char* trackName, double gameLapDist, std::vector<Point>& out, int& s1, int& s2,
              std::vector<Point>* pit = nullptr);

    // The road of the layout the last Load() picked, in WORLD x/z (not the
    // map's x,-z), for the radar: per waypoint the centre and both edges
    // (track limits, wp_width's road left/right; left = pos - perp * width,
    // as the AIW's own LEFT/RIGHT paths confirm). 'loop' closes on itself;
    // 'pit' runs entry to exit. Null when the last Load() found none, or was
    // for another track than the one driven now (SetTrack): with the map
    // hidden nothing is loaded for a new track. Any thread; the object is
    // never changed once published.
    struct RoadPoint { float x, z, lx, lz, rx, rz; };
    struct Road
    {
        char track[64] = {};
        std::vector<RoadPoint> loop, pit;
        // The pit-lane speed limits in the layout's .gdb, km/h, 0 = not given:
        // NormalPitKPH, RacePitKPH, QualPitKPH (396 of the 482 installed .gdb
        // files have the first two).
        float normalPitKph = 0.0f, racePitKph = 0.0f, qualPitKph = 0.0f;
    };
    std::shared_ptr<const Road> CurrentRoad();

    // The session now (ScoringInfoV01::mSession), from the scoring thread,
    // and the track's pit-lane limit for it in km/h: race 10-13 RacePitKPH,
    // qualifying 5-8 QualPitKPH, else (or where those are missing)
    // NormalPitKPH. 0 = not known (no AIW layout loaded, or none in its .gdb).
    void SetSession(long session);
    void SetTrack(const char* trackName);   // ScoringInfoV01::mTrackName, scoring thread
    double PitLimitKmh();

    // For tests: inflates a zlib stream; false if it is not valid.
    bool Inflate(const unsigned char* src, size_t n, std::vector<unsigned char>& out, size_t expected);

    // The MAS 2.90 reader, shared with CarModel (car 3D models). 'file' is a
    // Win32 HANDLE opened for reading. ReadMasEntry inflates when needed.
    struct MasEntry { std::string name; unsigned long long offset; unsigned csize, usize; };
    bool ReadMasTable(void* file, std::vector<MasEntry>& out);
    bool ReadMasEntry(void* file, const MasEntry& e, std::string& out);
    // The game's install folder (<game>, from <game>\Bin64\Plugins\x.dll).
    bool GameFolder(std::wstring& dir);
}
