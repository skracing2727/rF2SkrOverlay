# How rF2SkrOverlay works

For a programmer who has never seen this code. Written 2026-12-30 from the code of build 26.12.29.2 (public version: 26.12.29.1), the development log, the code reviews and the old conversations.

How sure each statement is:

- **[C]** checked in the code on 2026-12-30.
- **[M date]** measured on that date, with how.
- **[O]** from old notes, not checked again.
- No mark in a table of problems: the "Checked" column says it.

"The user" in the code comments is the author, whose HUD this is. F-numbers in comments (F123) are findings of a code review of 2026-11-24. "Not driven" means built, but no record of a check in the game.

Contents: [1 What it does](#1-what-the-program-does-and-for-whom) · [2 Map](#2-map-which-file-does-what-and-how-the-data-moves) · [3 Set up, build, test](#3-set-up-run-build-and-test) · [4 Strategies](#4-the-main-strategies-and-why) · [5 Problems solved](#5-problems-solved) · [6 Tried and failed](#6-tried-and-failed-do-not-do-again) · [7 Formats](#7-file-formats-memory-layouts-and-outside-programs) · [8 Limits and known problems](#8-limitations-and-known-problems) · [9 Tested](#9-tested-and-not-tested) · [10 Open](#10-open-questions-and-ideas)

---

## 1. What the program does and for whom

A driving HUD for rFactor 2, for people who race it on a PC with a variable refresh rate screen (G-Sync, FreeSync). One DLL, `rF2SkrOverlayPublic.dll`, in `rFactor 2\Bin64\Plugins`. No window, no installer, no other program.

It draws inside the game's own picture: radar, side bars, gear and speed with shift light, ABS/TC and lockup, pedal trace, lap delta, mini sectors, standings, gap box, fuel, fuel saving, tyre wear and target, tyre, brake and engine temperatures, brake bias, track map, weather, force feedback, G-force, DRS, warnings, wheel button presses, frame times and a benchmark. Every box can be moved, resized, recoloured and switched off in the game, per car. It only works while driving: there is no replay view.

**Why it exists.** Any window on top of the game, even an invisible click-through one, makes Windows send each frame through the desktop compositor (*Composed Flip*) instead of straight to the screen (*Independent Flip*). That adds delay and breaks the variable refresh rate, which is felt as micro-stutter. Measured on the author's PC with CapFrameX [M 2026-08-31]: 3.7 ms from Present to screen without an overlay window, 13.5 ms with one; rF2 with this plugin and a 140 FPS cap: 2.4 ms, still Independent Flip.

It does **not** replace a race engineer app (CrewChief talks, this HUD does not), does not record telemetry, and does not work in Le Mans Ultimate (section 6).

---

## 2. Map: which file does what, and how the data moves

### The path of the data

```
rF2 callbacks                     stores (one per subject)              boxes (Draw)            screen
UpdateScoring    ~5 per second -> work it out, keep a small State  -> copy the State      -> Renderer: triangles
UpdateTelemetry ~100 per second -> under the store's own lock          on the render thread   -> game's back buffer
ForceFeedback   ~400 per second
                                      |
                                      v  "something new to save" flag
                                  save thread: files, only at the finish line or out of the car
```

- A box never talks to the game. It copies its store's `State` under a short lock and draws the copy. [C]
- `Plugin.cpp` is the switchboard: it receives every game callback and passes it on in a fixed order. The order matters (section 8, "must not be changed"). [C]
- `Overlay.cpp` is the frame: it is called from the hooked `Present`, saves the game's Direct3D state, lets every box draw, and puts the state back. [C]

### Threads

| Thread | Who starts it | What runs on it |
|---|---|---|
| Render | the game (`Present`) | all drawing, layout mode, `Shortcuts::Poll` |
| Scoring callback | the game, about 5/s | positions, laps, standings, map, warnings |
| Telemetry callback | the game, about 100/s for your car [M 2026-12-29, log] | pedals, gear, fuel, tyres |
| Force callback | the game, 400/s | force feedback samples |
| Save thread | `Persist.cpp` | writes the files. Exceptions: a car change writes the layouts file on its own short job; at the start the game's thread makes or extends the INI and starts the log; at the end `FlushAllNow` saves itself if this thread is gone |
| Input | `Shortcuts.cpp` | keyboard, wheel buttons, key presses to rF2, 100/s |
| Stats poller | `PerfStats.cpp` | GPU load and power, memory, replay file |
| Sound | `Sound.cpp` | the beeps |
| Weather | `Weather.cpp` | the two forecasts |
| Car lookup | `RealtimeState.cpp` | asks rF2 which car model you drive |
| Car shape, map, layout, percentiles | `CarModel`, `TrackMap`, `CarLayout`, `Benchmark` | short jobs |
| Update check | `UpdateCheck.cpp` | one question to GitHub per start |

Every store has its own lock because nobody measured whether rF2 calls the callbacks from one or from several Windows threads. Do not remove locks on the assumption that it is one.

### One frame (`Overlay.cpp`, `PresentBody`)

1. Bind to the swap chain; make a new render target view; save the game's state.
2. `Renderer::BeginFrame`, `Shortcuts::Poll` (applies button presses), `CarLayout::Poll`, layout mode's own start.
3. The driving boxes, only in the car or with the shortcut list open. (With the HUD switched off all boxes are skipped; only its own messages are drawn, and the frame is finished as usual.)
4. Boxes shown everywhere: performance line, benchmark, clock, cost.
5. Layout mode: keep boxes on the screen, handles, dragging.
6. Top layer: shortcut list, settings window.
7. `Renderer::EndFrame`: upload, all shapes, then all text. Put the game's state back. Then the real `Present`.

### Files

**Entry and drawing**

| File | Role |
|---|---|
| `Plugin.cpp` | game callbacks, who "your car" is, when to save |
| `Hook.*` | finds and patches `Present` and `ResizeBuffers` |
| `Overlay.*` | the frame, the radar, performance line, clock |
| `Renderer.*` | shapes and text; font atlas; one vertex buffer for shapes, one for text |
| `RenderThrottle.h` | lets a box keep its finished shapes for some frames |
| `Fonts.rc`, `FontResources.h`, `fonts\` | DejaVu Sans Mono inside the DLL, for PCs without Consolas (Linux) |

**Settings, layout, input**

| File | Role |
|---|---|
| `Config.*` | all settings as global structs; reads and writes the INI |
| `Layout.*`, `LayoutSpot.h` | layout mode: drag, resize, snap, tile |
| `CarLayout.*` | one saved layout per car |
| `SettingsBox.*` | the settings window of a box |
| `HoverHelp.*`, `HoverHelpText.h`, `HoverHelpOwn.h` | floating notes that say what the mouse is on, while not driving; the texts |
| `Shortcuts.*` | on/off keys, shortcut list, wheel controls and menus, quick chat |
| `ButtonLog.*` | which wheel buttons were pressed |
| `CoverBox.*` | plain rectangles that hide parts of the car's own display |

**Driving**

| File | Role |
|---|---|
| `GearDisplay.*` | gear, speed, shift light, ABS/TC, limiter, lockup box, warnings lines |
| `PedalTrace.*` | pedal graph; also measures wheel slip for the others |
| `BrakeCue.*` | the braking-point beep |
| `DrsCue.*` | DRS beep and state |
| `LapDelta.*` | lap delta; the source of reference laps for others |
| `MiniSector.*` | 200-piece strip above the delta bar |
| `GForce.*`, `FfbGraph.*`, `FfbLevel.*` | G circle, force feedback spectrum, strength and clipping |

**The field and the track**

| File | Role |
|---|---|
| `RelativeTiming.*` | standings and gap box |
| `CarState.*` | smooth positions of all cars for the radar |
| `CarModel.*` | real car sizes from the cars' 3D files |
| `ProximityHue.*` | bars at the screen's sides |
| `TrackMap.*` | the map |
| `TrackAiw.*` | reads the track's own files: road edges, pit lane, pit limit |
| `TrackAlerts.*` | stopped cars, flags |
| `PitStint.*`, `LastLap.*`, `LastFlyer.*` | stops and stint laps, last lap notice, last qualifying lap |
| `DriverAbbrev.*` | three-letter codes, accents to plain letters |
| `PenaltyReplay.*` | penalty kind, time and reason |

**Fuel, tyres, temperatures, weather**

| File | Role |
|---|---|
| `FuelStore.*` | fuel per lap, pace, laps left: the one source for all of it |
| `PitWindow.*` | the pit window for fuel and for tyres: maths and bar |
| `FuelTyrePanel.*`, `FuelSave.*` | fuel, tyre and brake bias boxes; fuel target |
| `TyreWear.*`, `TyreSave.*`, `WearSpread.*` | wear per lap, wear target, box plots |
| `TyreStore.*`, `TyreTemps.*`, `BrakeTemps.*`, `EngineTemps.*` | compounds, temperatures |
| `Conditions.*`, `Weather.*`, `SessionMults.*`, `SetupInfo.*` | wetness and tyre call, forecasts, multipliers, brake bias |

**Machinery**

| File | Role |
|---|---|
| `Persist.*`, `StoreFile.h`, `Log.*` | save thread, safe file replacement, log |
| `RealtimeState.*`, `DamageStore.*`, `ReplayInfo.*` | shared flags and car key, damage, replay file size |
| `EcoThread.h`, `Sound.*` | low-power threads, sounds |
| `PerfStats`, `FrameRate`, `FrameLatency`, `InputLagEstimate`, `GpuEngineUsage`, `AmdGpuPower`, `Profiler`, `Benchmark` | measuring the PC and the HUD itself |
| `UpdateCheck.*` | is there a newer release? |
| `Version.h` | the version number, written by `tools\genversion.py` at each build |

---

## 3. Set up, run, build and test

**Run.** Copy the DLL to `rFactor 2\Bin64\Plugins`, start the game, switch the plugin on in rF2's settings (a new plugin starts disabled). The INI is made at the first start, next to the DLL. The log is `rFactor 2\Bin64\rF2SkrOverlayPublic.log`: beside the game, not beside the DLL. Look there first.

**Build.** Needs Visual Studio 18 Build Tools (the path to `vcvars64.bat` is written in `build.bat`) and Python (for the version number). Run `build.bat`. Result: `build\rF2SkrOverlayPublic.dll`. It compiles everything each time.

- The rFactor 2 SDK headers `InternalsPlugin.hpp` and `PluginObjects.hpp` are Studio 397's and not in this repository. The README says where to get them; `build.bat` looks in `RF2_SDK_DIR`, the game's folder and `sdk\`.
- Version = `YY.MM.DD.<build of that day>`, counted in `build\version_counter.txt`. Deleting `build\` resets the count.
- `/EHa` is needed: without it locks stay held after a caught fault. A PDB is written next to the DLL; keep it if you want to read a crash of that build later, the next build overwrites it.
- rF2 locks the DLL while it runs: close the game before copying a new one.

**Test.** There are no automatic tests for the HUD:

- Driving, and reading the log (what to do: CONTRIBUTING.md). Several modules write a line exactly so that a mistake can be seen there.

---

## 4. The main strategies, and why

### 4.1 Hook `Present` instead of opening a window
`Hook.cpp` makes a throwaway device and swap chain, reads the address table all `IDXGISwapChain` objects share, and replaces slot 8 (`Present`) and 13 (`ResizeBuffers`). [C] The alternatives were checked and rejected: an overlay window (breaks VRR), rF2's own draw callbacks (they hand out DirectX 9 pointers and do nothing in the DX11 renderer), rF2's native HUD files (fixed elements, no scripting), rF2's web overlays (a window again). [O]
The hook is installed at the first `StartSession`, not at plugin start: a tester got a black screen with NVIDIA Surround, probably because the throwaway swap chain was made while the game was still going full screen. Never confirmed. [O]

### 4.2 Data from the plugin callbacks, not from shared memory
The first version read the shared memory plugin: copied struct layouts and a 100 KB copy each frame. The callbacks give the same data without that risk. [O]

### 4.3 Draw little, and rarely
All boxes add triangles to shared lists (one for shapes, one for text), so the whole HUD is a few draw calls. `RenderThrottle` lets a box keep its finished triangles and only rebuild them now and then, mostly 5 to 25 times a second (force feedback graph 60, cover boxes 1). Not throttled: what follows fast motion (radar, side bars, pedal trace, G-force, beep readout) and small things such as the LAST LAP sign and the button presses. The throttles start at different moments so they do not all rebuild on one frame. [C]
Cost of the whole HUD: 1.4 to 1.8 ms a frame at first, 2.38 → 0.12 ms on 2026-11-19 when the map line stayed on the GPU, now median 0.13 ms, 99 % under 0.20 ms [M 2026-12-29, 244 spans of 10 s in the log, 3840x2160 at 140 FPS].

### 4.4 Never write to disk while driving
Writing the INI on the render thread cost 5 to 30 ms [M 2026-11-23]. So every store only marks itself changed. The save thread writes when you cross the finish line or leave the car. Learned data at the line; settings and layouts only out of the car. Losing the last lap's data in a crash is accepted. [C]

### 4.5 Learn from clean laps, and use the median
Fuel per lap = median of the last 10 good laps, pace = median of the last 5. An average is spoiled for a long time by one safety car lap. "Clean" = you drove all of it, no pit lane, no garage, no full-course yellow, lap flag never 0, not the first race lap, and not far slower than your pace. The first real lap of a session replaces the saved value. [C]

### 4.6 Fuel and laps left (`FuelStore.cpp`)
- Fuel is only in telemetry, lap validity only in scoring, and both see the line at different moments. Each side posts an item with the time of the crossing; they are joined when less than 2 s apart. [C]
- Laps outside 0.7 to 1.4 times the median are refused, but three refusals that agree replace the history: a history learned behind a safety car would otherwise refuse every normal lap. [C]
- Fuel per lap is saved divided by the session's fuel multiplier. Without that one 6x race spoils the file. [C]
- Laps left in a timed race: the leader's first crossing after 0:00, then your next one, each at the fastest *recent* lap, so the count errs one lap high. In a lap race the laps of a leader of another class are scaled by pace. [C]
- Which field to use in a box (`FuelStore.h`): `raceLapsRemainingEstimate` = laps you still drive to the flag; `racePlanLaps` = laps to plan fuel for (one more in a timed race); `lapsLeft` = only the lap limit minus your laps, not right for a lapped car.
- The fuel target ends at the race end plus one lap (decision of 2026-12-12). It is worked out again each lap; the "Stint target" row keeps the value from the start of the stint. [C]
- Fuel is not burnt evenly round the lap, so the bar compares with a learned curve of 50 pieces, not with a straight line. [C]

### 4.7 Gaps (`RelativeTiming.cpp`)
A gap is the *time* you need to the other car's place, read from a reference lap (this session's, else the saved best). Distance divided by speed is wrong: it grows in every slow corner. Last resort before any lap exists: constant speed. [C]
For a car on your own lap in a race rF2's own timing is used, so the table and the gap box agree. Whole laps are turned into seconds with the median of your last 7 laps. The table is in track order by default, with the leader pinned on top. After your finish it freezes, because rF2's numbers go wild. [C]

### 4.8 Lap delta and best laps (`LapDelta.cpp`)
Each scoring tick adds (distance, time). A lap is a reference only if its trace covers 5 to 95 % of the track. rF2's `mCountLapFlag`: many servers report 1 on normal laps, so 1 is accepted for the session best; the *saved* best needs 2, because 1 is usually a cut. [C] Best laps are kept per car model and track. Other modules (mini sectors, standings, map) take their reference from here.

### 4.9 Radar (`CarState.cpp`, `Overlay.cpp`)
Every car's telemetry comes at its own moment. Drawing the newest samples jitters. So 8 samples per car are kept and all cars are drawn at one common moment in the past: 1.5 times the slowest car's sample gap plus 10 ms, between 40 and 300 ms. Never predict ahead: it overshoots when a car slides. [C]
Red = 4 m ahead, 5 m behind, 10 m sideways, centre to centre: numbers the author chose after driving.
Car sizes come from the car's own 3D files where they can be read (62 of 114 installed cars [M 2026-12-04]), else from a table per class.

### 4.10 Track map (`TrackMap.cpp`, `TrackAiw.cpp`)
Source order: the track's own AIW file, a lap recorded earlier, a TinyPedal SVG, else record the next clean lap. The line is the middle of the road, not the AI's racing line. Cars are placed by lap distance along the line, never by world position. [C]

### 4.11 Shift light (`GearDisplay.cpp`)
You set the shift point (70 to 100 % of max RPM per car). Only the *timing* is learned: your reaction time and a small correction per gear. An earlier version learned the point itself and simply copied the driver's habit. [C]

### 4.12 ABS and TC
rF2 does not tell plugins when they work. TC = raw throttle above filtered throttle by more than 5 %, ignored for 0.35 s after a gear change. ABS in the box = one wheel's brake pressure under 85 % of what pedal and bias predict while another is over 95 %. ABS in the pedal trace is a separate method that learns the normal pressure per 5 % of pedal. Both can be wrong, so both have an off switch. [C]

### 4.13 Weather (`Weather.cpp`, `Conditions.cpp`)
Two forecasts: rF2's own (local web interface) and Open-Meteo at the track's coordinates. With real weather on, rF2 still returns an unused preset, so its forecast is hidden when it is more than 6 °C off the real air temperature. Only coordinates are sent out. [C] The wet-tyre call is at 20 % average wetness of the racing line: a decision of the author, not a measurement.

### 4.14 Input (`Shortcuts.cpp`)
The wheel is read with DirectInput (winmm only sees 32 buttons), 100 times a second on an own thread. rF2's levels (TC, ABS, roll bars, field of view) cannot be read or set by a plugin, so the HUD presses the *keyboard* key that rF2 has bound to it: 60 ms down, 50 ms between. rF2 holds one binding per control; if it is on the wheel, the HUD cannot press it. The "+3" shown counts presses, it is not the car's value. Two menus: by default two rotaries choose a setting, two buttons change it and a centre rotary walks the on/off list, button numbers from the INI (0 = none). With `MozaKsWheel=1` the button numbers of that wheel are used and each of five controls keeps one function of its own, picked in one list with the left stick. [C]

### 4.15 Layouts
One section per car in `rF2SkrOverlayPublic_Layouts.ini`, with every box's place, size and on/off. Quick chat, the shortcut list and the layout mode banner are the exception: one place for all cars. **An update never resets or moves a saved layout** (decision of 2026-12-22). A box that is new in an update is named in a message, and is moved only if it is still at its built-in place and lies on another box. A car never seen before gets all boxes, tiled. [C]

---

## 5. Problems solved

Checked: *user* = the author confirmed it after driving; *log* = seen in the log; *simulated* = seen in a picture drawn without the game; *test* = small test program; *review* = found and fixed by reading code; *?* = nothing written down.

### Crashes and freezes

| Problem | Cause | Solution | Checked | File |
|---|---|---|---|---|
| Game hung at start (08-31) | first version was a `dinput8.dll` proxy calling `LoadLibrary` inside `DllMain` | became a normal rF2 plugin | user | Plugin |
| White screen, then crash | rF2's web pages (Chromium) have their own swap chain and device; ours was made on the first one seen | bind per swap chain, ignore those under 640x480, restore all state | user | Overlay |
| A handled fault became a hard crash | resources made again each frame after the fault | HUD switches itself off after 3 faults | ? | Overlay |
| Stack overflow in the hook | guard page not restored | `_resetstkoflw()` is the first call in the handler | ? | Overlay |
| Game vanished without a log line, code 0xC0000409, several times | `sprintf_s` into a short buffer ends the process; `__except` cannot catch it | right sizes, `_TRUNCATE`; also a handler that counts bad parameters and goes on | crash dump | Plugin, GearDisplay |
| Crash at game exit | a running `std::thread` object was destroyed; rF2 can close without calling `Shutdown` | the thread object is never destroyed | test before and after | Weather |
| Game froze 13 s after leaving the box | a dashed-line loop advanced by a float step that became 0 | steps of whole dash cycles | user, 14 minutes | FfbGraph |
| Text broken on Linux/Proton | Consolas missing; one large glyph set shrunk 7 times | DejaVu built in, three glyph sizes | test on Windows without Consolas | Renderer |

### Stutter and cost

| Problem | Cause | Solution | Checked | File |
|---|---|---|---|---|
| Whole HUD flashed | vertex buffer full, shapes dropped | 200000 vertices, drops are logged, Benchmark has its own limit of 60000 | user | Renderer, Benchmark |
| 1 to 2 ms waits when the GPU was the limit | `Map(DISCARD)` each frame | ring buffer, `NO_OVERWRITE`, discard only at the wrap | log, steady 0.136 ms | Renderer |
| 90 % of the HUD's cost was the map line | rebuilt each frame, 20000 vertices | kept on the GPU in about 12 pieces | log | TrackMap |
| 6 ms spikes | Windows' GPU counters read on the render thread | own thread | log | PerfStats |
| 5 to 30 ms spikes | INI and log written while driving | save thread, out of the car | log | Config, Persist |
| Pedal lines shimmered | placed at parts of a pixel | whole-pixel scrolling | user | PedalTrace |
| Radar cars jittered | see 4.9 | common delayed clock | ? | CarState |

### Wrong numbers

| Problem | Cause | Solution | Checked | File |
|---|---|---|---|---|
| Radar turned by 180°, cars turned the wrong way | rF2's +x points left and +z back | both axes negated; drawn angle = player minus car | user 09-02 | Overlay |
| Lap delta swung wildly; every gap +0.0 | half laps (out lap, grid) taken as reference | trace must cover 5 to 95 % | user | LapDelta, RelativeTiming |
| No delta online | servers report lap flag 1 | accept 1 for the session best | user | LapDelta |
| Best lap 0.121 s short | first sample after the line stood for 0 m | a (0, 0) point is added | file compared | LapDelta |
| Lapped cars' gaps jumped 86 to 101 s | one odd last lap used per whole lap | median of 7 laps | log 10-22 | RelativeTiming |
| Race order upside down on one server | `mTimeBehindLeader` sent as a negative number | use its size | ? | RelativeTiming |
| Table stuck in the next race | rF2 can send scoring between `EndSession` and `StartSession` | freeze lifted by session number, clock or phase | ? | RelativeTiming |
| Pit stop counts too low online | rF2 misses other cars' stops | the HUD counts them itself | ? | PitStint |
| 16 l per lap instead of 3 | one bad saved value filled the history | median; saved at 1x; the first real lap replaces it | ? | FuelStore |
| Fuel 15 l too low after a stop | raw last lap used as pace | median of clean laps | ? | FuelStore |
| "LAST LAP" shown the whole race | before the green flag `mEndET` is the countdown | nothing before phase 5 | not driven | LastLap |
| Brake temperature 273 too high | rF2 gives Kelvin although its header says Celsius | subtract 273.15 | recordings | BrakeTemps |
| Pit limit 75 in a 60 lane | highest speed was learned | steady speed at full throttle; the track file's limit comes first | not driven | GearDisplay, TrackAiw |
| Limiter "on" at 212 km/h | rF2 reports it so while the AI drives | ignored under AI | user | GearDisplay |
| Yellow flash at each upshift | the throttle cut of a gear change looks like TC | TC ignored 0.35 s after a shift | user | GearDisplay |
| Map crept from the screen's edge | the box is square until the map loads, was pushed inside and that place saved | shown place kept apart from the saved place | simulated 12-28 | TrackMap |
| Two cars of a class shared a layout | key was the class | key is the car's folder | user | CarLayout |
| Knobs pressed old keys | INI keys beat rF2's bindings | no key built in; rF2's own binding is used unless the INI has a key | test on the real file | Shortcuts |
| Rotary clicks missed | input thread in Windows efficiency mode | that thread and the sound thread stay out of it | by elimination | Shortcuts |
| "10 s" of pedal trace showed about 14 s | the code counted 144 samples a second, telemetry gives about 100 | the real rate is measured and used | recordings: 100 a second; not seen in the game | PedalTrace |
| ABS marked at every release of the brake | the pressure was compared with a pedal smoothed over 0.08 s, which lags at a release | compared with the lower of the pedal and the smoothed pedal | nine recorded cars: marks at releases 5-25 % -> 0-4 % of the braking time, marks with the pedal held unchanged | PedalTrace |
| Wear spread: the "this lap" dot stood still | it showed the finished lap from the first line on | only for the seconds set, as in the tyre box | code | WearSpread |
| Random red and green mini-sectors on straights | up to 10 ms of the crossing tick counted for the wrong side | the tick is split at the boundary | simulated: error 3.3 km/h on average, worst 9 -> 0 | MiniSector |
| Spa's weather at a track with "Spain" in its name | "spa" was found inside the word | "spa" must stand alone | test | Weather |
| SB and PB numbers jumped about after the line | no hold after a lap without a time; the trend was measured across the line, so the old lap's delta counted as time won or lost | every crossing holds 5 s; the trend starts afresh | 369 recorded laps: largest change in the first 5 s 68 s -> 0.03 s | LapDelta |
| A best lap was gone after a restart | the car had rolled back a little: saved, but refused when read | the trace never steps back | simulated | LapDelta |
| No reference lap above 360 km/h | check on impossible speed too low | 540 km/h | code | LapDelta |
| "+1L" rows or the class leader missing from the standings | cutting to "cars shown" took the last row | they stay; the farthest car goes | 100000 random tables | RelativeTiming |
| Wrong car shape for some liveries; new cars only after a restart | the shape was kept per model file, without the body parts; the car list was made once | kept per body parts too; the list is made again when the car folders changed | code | CarModel |
| Fuel or tyre use far too high after a rolling start | the first race lap holds all pace laps | that lap teaches nothing | code | FuelSave, TyreSave, TyreWear |
| First brake temperature lap wrong | a lap joined halfway counted as whole | only laps seen from the line | code | BrakeTemps |
| A slider in the list fell back | saved only by its own row, which can scroll away during the drag | saved when the button comes up, wherever the row is | code | Shortcuts |
| A learned pit limit or shift point lost | a failed write was not tried again | tried again, up to three times | code | GearDisplay |
| One failing store could cost the others their save | one exception ended the whole save pass | each store has its own guard | code | Plugin, Persist |
| Possible crash at exit | some threads could outlive the DLL | the DLL stays loaded if one does (`PinModule.h`) | code, never seen | all with a thread |
| No HUD after the plugin was stopped and started | the hook and some threads never started again | they do; another program's hook is left alone | not driven | Hook and others |
| Last flying lap: far too early "too late" | guess for the out lap 20 to 40 s too long; one slow out lap was believed | guess from recordings; record of the ten fastest, fastest used, 5 s margin in the pits | replay | LastFlyer |
| New installs differed from old INIs | two lists of defaults | `Config.h` now equals the INI text; dead lines removed | script | Config |

More, per version: `CHANGELOG.md`.

---

## 6. Tried and failed: do not do again

**Getting into the game**
- `dinput8.dll` proxy: no control over when it loads, and it sits in the input path.
- Hooking at plugin start: see 4.1.
- Any permanent window over the game, for any reason: that is the problem this project exists to solve.
- Le Mans Ultimate: its plugins run in a separate program (`PluginsAdapter.exe`), so there is no `Present` to hook. A tester's version in a transparent window worked but stuttered on the author's PC and was removed on 2026-12-22.
- Keeping the render target view between frames: the game's resize then fails.

**Changing the car from a plugin**
- Shaking the wheel through `ForceFeedback()`: called 400 times a second and accepted, but rF2 throws the changed value away. Tested with 1700 changed calls and a steady 25 % pull on 2026-10-11: nothing felt.
- Traction control from the plugin: dropped 2026-10-24, not verified whether it could work.
- Reading TC, ABS or roll bar levels from the setup file: not reliable.

**Measuring**
- `GetThreadTimes` for CPU time: only moves in 15.6 ms steps. Use thread cycles minus the time inside `Present`.
- GPU time from timestamps between two frames: counts idle time under a frame cap. Use Windows' busy percentage times the frame time.
- CPU package power: needs a kernel driver and can upset anti-cheat software.

**Radar and gaps**
- Predicting positions; a fixed 40 ms delay; the newest raw samples: overshoot, jumps, jitter.
- Distance divided by speed as a gap.
- A gap colour from the trend: replaced by one verdict per sector.
- A radar road of one width round the AI line: does not fit the tarmac. Use each point's own edges.
- One rotation for all maps, or turning a mirrored map until it fits: only a flip can do that.

**Learning**
- Learning the shift point from the driver's shifts: it copies the habit.
- A beep lead that follows the measured reaction: the driver brakes later and later, the lead grows and grows. It is fixed at 0.3 s now; the learning code is still there, off.
- Engine temperature "normal" after a fixed 120 s, or letting high readings raise it: amber most of the time, or never when it matters.
- The highest speed as pit limit.

**Drawing**
- The pedal trace through a throttle: it jumps. Whatever scrolls must be drawn every frame.
- 8-bit vertex colours, single-channel font texture with automatic mipmaps, one big glyph size: see `Renderer.cpp`.
- An icon in every box (2026-11-28): removed the same day.
- "HUD always on" (removed 2026-12-03): it covered the game's menus.

**Threads**
- Fixing threads to efficiency cores: breaks on CPUs without them. Windows' efficiency mode is used instead.
- Waiting without a time limit for a worker on the render thread.

**Working on the files**
- Rewriting `player.JSON` or `Controller.JSON` with a tool that changes Windows line endings: rF2 calls the file invalid, loads defaults and later saves them over your settings. Edit bytes only, game closed, with a copy.
- A `//` comment that ends in a backslash swallows the next line of code. Easy to do with Windows paths.

---

## 7. File formats, memory layouts and outside programs

### Our files (all next to the DLL)

| File | Content |
|---|---|
| `rF2SkrOverlayPublic.ini` | settings, one section per box. Missing keys are added at start, existing lines are never touched |
| `rF2SkrOverlayPublic_Layouts.ini` | `[car:<vehicle folder>]` (or `[class:<class>]` when the folder is not known), lines `<Section>.<Key>=<value>` of the main INI, and `LayoutBuild=`; `[_ModelClass]` = which class a folder belongs to; `[_BoxesBeforeNewCar]` = which boxes were on before a new car switched them all on |
| `BestLaps\<car>__<track>.csv` | line 1 lap time in s, then `distance,time`. The word `cleared` = deleted by the user: must stay |
| `BestLaps\<car>__<track>.outlaps` | `outlaps 1`, then up to ten out laps, fastest first: `lap,<s>,<m>,<start m>,<date>,<points>` and that many `metres,seconds` lines |
| `FuelStats\<car>__<track>.txt` | litres per lap at 1x, pace in s, the word `norm` (without it the litres are ignored) |
| `FuelStats\..._profile.txt`, `..._tyreprofile.txt` | 51 points of the fuel and tyre use round the lap |
| `ShiftTargets\<class>__<car>.txt` | shift point as a share of max RPM (0 = use the INI), then 9 corrections |
| `PitLimits\`, `PitLaneLimits\` | one line, km/h |
| `rF2SkrOverlayPublic_TrackMaps\<track>.svg` | recorded maps in TinyPedal's format, points are (x, -z) |

File names are made safe by `StoreFile::SafeName`; it adds a number to names with letters outside plain ASCII, so two of those never share a file ("A B" and "A_B" still would). Learned files are written as `.tmp` and then renamed. The two INI files are changed in place with Windows' own INI functions; only adding missing keys at the start rewrites the main INI as a new file and renames it.

### rFactor 2's files that are read

| File | For what |
|---|---|
| `UserData\player\Controller.JSON` | key bindings. `[device, code]`: device 0 = keyboard with DirectInput scan codes, 89 = nothing; wheel button b has code b + 31 |
| `UserData\player\player.JSON` | quick chat texts, vehicle file, replay settings |
| `Installed\Locations\**\*.mas` | `.gdb` (pit limits), `.aiw` (road edges, pit lane) |
| `Installed\Vehicles\**\*.mas` | `.veh`, `.gen`, `.gmt` (car sizes) |
| `UserData\Replays\_vcr*.tmp` | size warning, penalties |

`.mas` archives (type `GMOTOR_MAS_2.90`): 16 bytes type, two seeds at 16 and 20, table size at 120, table at 124, scrambled; 256 bytes per file, name at +16, unpacked size at +252, packed size at +260 (past the entry: that is right); then zlib data. The reader in `TrackAiw.cpp` is a port of [nlhans/MAS2Extract](https://github.com/nlhans/MAS2Extract). Packed official content cannot be read.

Penalties (class 2 events in the live replay file; only there when rF2 has "Record Replays" on and "Record To Memory" off): type 5 given (byte 0: 0x40 = drive-through, low 6 bits = seconds, then 2 bytes, then the reason), type 6 by an admin, type 7 served.

### rFactor 2 plugin facts that cost time

- `ScoringInfoV01::mLapDist` is the track's length; `VehicleScoringInfoV01::mLapDist` is the car's position.
- Cars must be matched by `mID`, never by their place in the array: it follows the running order. IDs are used again online.
- +x is the car's left, +y up, +z back. Wheels: FL, FR, RL, RR. `mWear` is life left, 1 to 0.
- Tyre temperatures and brake temperature are in Kelvin, water and oil in Celsius. Tyre temperature index is left, centre, right, not inside and outside.
- `mSector` is 1, 2, 0. `mSectorFlag[i]` is sector i + 1. `mSession` 5 to 8 qualifying, 10 to 13 race. `mGamePhase` 5 green, 6 full-course yellow, 8 over.
- `mCountLapFlag` is reset quickly: keep the lowest value over the lap.
- `EndSession` can come before `ExitRealtime` (14 s before [M 2026-12-29, log]), and rF2 can close without `Shutdown`. Nothing may depend on it.
- Not available at all: car dimensions, roll bar values, TC/ABS activity, penalty kind, engine wear, wear across a tyre.

### Shared memory

| Name | Size | Content | Reader |
|---|---|---|---|
| `Local\SkrOverlay_PerfShare` | 40 bytes | uint32 magic 0x50524B53, version 1, int32 sequence at 8 (odd = being written), double CPU ms at 16, int64 time at 24, int64 frequency at 32 | the author's sensor feeder |
| `Local\SkrOverlay_FrameRing` | ring of 4096 | per frame time and CPU ms | none found today |

### Outside programs

| What | Address or library |
|---|---|
| rF2's web interface | `http://127.0.0.1:5397`: `/rest/race/car` (car model), `/rest/sessions/weather` |
| Open-Meteo | `https://api.open-meteo.com/v1/forecast`, coordinates only, every 15 minutes |
| GitHub | latest release of the repository, once per game start |
| AMD driver | `atiadlxx.dll` for GPU watts |
| Windows | GPU Engine counters (PDH), DirectInput 8, `SendInput` |

---

## 8. Limitations and known problems

The bugs found while documenting (2026-12-30) were fixed the same day and stand in section 5, with their cause. Known and left as they are, because they are rare, small or not certain (unused code and settings are not listed):

### Bugs

| Where | What goes wrong | Sure? |
|---|---|---|
| `FuelSave`, `TyreSave` | a lap joined halfway counts in the average of recent use (not in the learned curve) | fairly sure, rare |
| `BrakeTemps.cpp` | a car or team name that happens to hold a short key ("eve", "f3") gets that group's temperature colours | possible, never seen |
| `FuelSave.cpp` | learns only while its box is on | sure, left on purpose |
| `RelativeTiming.cpp` | another car's sector 3 time uses its last lap time on the line tick, which might still be the lap before. For your own car it is always the new one (250 recorded laps) | not checked |
| `GForce.cpp` | the trail lasts about 1.2 times `TrailSeconds` | sure, small |
| `FuelTyrePanel.cpp` | the FUEL SHORT and TYRE WEAR messages also come while their boxes are hidden, as long as the panel is on | sure, maybe wanted |
| `Config.cpp` ReadInt | text that is not a number reads as 0 instead of the default | sure, only after a wrong hand edit |
| `CarLayout.cpp` | if the loader thread cannot start, that car change is missed | never seen |
| `TyreWear.cpp` | "in the pits" is only rF2's pit flag, not the garage stall | effect not seen |
| `SettingsBox.cpp` | a few settings that do nothing any more can still show as rows | from the code |
| `Hook.cpp` | the hook is taken off without waiting for a frame being drawn at that moment | low risk, only at exit |

### Limits

- Mini-sectors: the distance is corrected about 5 times a second, so a boundary can still be off by a metre or so. A pale colour on a straight means little.
- The first lap of a race is never the session best, learns no fuel or tyre use: it holds the grid or all the pace laps. Chosen: the lap delta swung wildly at rolling starts before (2026-12-15).
- rF2's files are read from the profile folder `player` only, as CrewChief and TinyPedal do.
- `[Shortcuts] Enabled=0` stops all input of the HUD: hotkeys, wheel buttons, knobs and menus.
- Works only in the DirectX 11 renderer; draws on any swap chain of at least 640x480. VR: not tested, probably not working.
- Crash when the resolution or window mode is changed in the game: reported 2026-08-31, guarded since, never confirmed as cured. Set the mode before driving.
- `Display Latency` works only in exclusive full screen.
- rF2 itself crashed twice when its replay file passed 2 GB (2026-11-21, 2026-11-30). A limit in the game is likely, not proven. The HUD warns from 1.5 GB.
- With the track map switched off there is no radar road and no pit limit from the track file.
- Fuel can read one lap short early in a multi-class lap race if the leader makes extra long stops; engine temperatures can be learned too low on an oval; a slower car in a lap race can miss LAST LAP.
- If rF2's web interface is off or does not list the car, the car is known by its entry name, and learned data is split per livery. Layouts are not: the number is cut off.

### Must not be changed, and why

- The order of calls in `Plugin.cpp`: `LapDelta` before those that read its best lap, `PedalTrace` before `GearDisplay`, the "lap driven by you" flag re-armed after all learners.
- The test at the top of `TelemetryTick` that lets only your own car through: below it everything learns. Other cars' data there spoils saved files without any sign.
- `FlushAllNow` before the `Clear()` calls in `EndSession`: clearing wipes the names the files are saved under.
- `Persist::Start` after every store's `Init` in Startup, `Persist::Stop` last in Shutdown.
- `x = ReadFloat("Section", "Key", x)`: the same variable on both sides. Its address is how the settings window finds it.
- Section, key and control names: they are in users' files.
- No file writes on the game's or the render thread. No `sprintf_s` whose text might not fit.
- The minus signs in the radar maths.
- Shared memory layouts, without changing the reader and the version.

---

### Where to look first

| Complaint | Look at |
|---|---|
| no or wrong lap delta | log line "LapDelta: lap N complete ... countLapFlag=..." (recorded or not counted), then `LapDeltaStore::OnScoring` |
| wrong fuel | log lines "FuelStore: ...", the file in `FuelStats\`, then `FuelStore::OnScoring` |
| a box moved or is missing | log lines "CarLayout: ...", the car's section in the layouts file |
| wheel button does nothing | `Shortcuts.cpp` `KeyFor`: is the control bound to a keyboard key in rF2? |
| no HUD at all | log: was the hook installed, did three faults switch it off? |
| stutter | "DLL cost" in the HUD and the spike lines in the log |

## 9. Tested and not tested

**In the game, daily:** one PC, Windows 11, Radeon RX 9070 XT, 3840x2160, 144 Hz, Moza wheel. Public releases since September; testers reported on NVIDIA and Linux/Proton.

**Measured:** cost and latency (sections 1 and 4.3); `.mas` reader: all 1253 readable archives have the expected table size [M 2026-12-30]; AIW maps: 241 layouts read [M 2026-12]; penalties: more than 30 in 11 replays equal to rF2's results files [M 2026-12-03]; engine temperature method: 15 recordings, amber 0 to 2 % of the time [M 2026-12-23].

**Only simulated or never confirmed in the game:** the rolling start fix of the lap delta (2026-12-16), last lap logic of 2026-12-23, last qualifying lap, pit limit from a steady speed, the ABS learning in the pedal trace, all fixes of 2026-12-30 (section 5), the settings window's mouse wheel in the car, two-button Escape, radar smoothing of 2026-11-26 (no answer recorded).

**Never tested:** VR, HDR, two graphics cards, NVIDIA Surround since the fix, switching the plugin off and on in the running game, profile names other than `player`.

---

## 10. Open questions and ideas

**Not found out**
- Is index 0 of the tyre temperatures always the car's left side? One car's log fits (2026-12-29). There is a swap switch.
- Does `mTimeBehindLeader` move between line crossings? `LogSdkGapFields=1` was made to find out; no result was written down.
- Why some servers report lap flag 1 on normal laps.
- Do scoring and telemetry share a thread?
- Reason not found for many limits that read as common sense: the 0.05 ABS/TC threshold, 107 % slow lap, 0.35 s TC pause, 15 % and 0.7 to 1.4 in the fuel guard, 640x480, 250 ms / 1 s in the save thread. The comments say so where it matters.

**Decisions waiting**
- Wet-tyre call at 20 % or 40 % wetness (review F139).

**Ideas kept for later**
- From CrewChief: `mTimeBehindNext` for neighbours, stopped car judged against the usual speed there, a notice for disqualification.
- Height in the radar, so a car on a bridge is not a warning.
