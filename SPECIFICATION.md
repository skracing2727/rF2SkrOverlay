# Specification: requirements and rules

What the author asked for, with the date (2026) and where it is done. Recovered on 2026-12-30 from the old conversations and the development log. When a rule changed, only the last version is listed; "was" tells the step before.

State: **built** · **partly** · **not built** · **rule** (a way of working). "built, not driven" = no record that it was seen working in the game.

## A. Purpose and ground rules

| # | Requirement | Date | Where | State |
|---|---|---|---|---|
| A1 | No window over the game, ever: it breaks variable refresh rate. Draw inside the game's own frame | 08-31, again 11-22 | `Hook`, `Overlay` | built |
| A2 | Driving HUD only. No replay screen, no recording, no exporter: those are separate programs | 09-12 | - | rule |
| A3 | No disk writes while driving: only when crossing the finish line or leaving the car | 09-04, exact moments 11-23 | `Persist`, `Plugin` | built |
| A4 | Save only what is useful in the next session | 11-23 | `PitStint` keeps nothing | built |
| A5 | Every new box: drawn through `RenderThrottle`, heavy sums not per frame, own threads in efficiency mode, a limit on vertices | 11-24 | `RenderThrottle.h`, `EcoThread.h` | rule |
| A6 | When the HUD is hidden everything is inactive: no sounds, no keys, no learning; only its on/off key works | 12-03, 12-13 | `Shortcuts`, `Plugin` | built |
| A7 | Out of the car only the performance line, clock, benchmark, DLL cost and messages show (was: "HUD always on" option, removed 12-03) | 09-12, 12-03 | `Overlay` | built |
| A8 | Look first at how CrewChief and TinyPedal do something; their code may be used with credit | 11-24 | README | rule |
| A9 | Test one change at a time | 09-02 | - | rule |

## B. Layout and settings

| # | Requirement | Date | Where | State |
|---|---|---|---|---|
| B1 | Every box can be dragged and resized in the game, with the corner squares only (the pedal trace also has side handles for its width) | 09-03, 11-22 | `Layout` | built |
| B2 | A layout per car, by car model, not by class | 11-24, 12-14 | `CarLayout` | built |
| B2b | All numbers of a car share one layout | 12-30 | `CarLayout` | built |
| B2a | The knob setting box, the message box and the wheel menu are placed and sized per car too | 12-30 | `CarLayout` | built |
| B3 | **An update never resets or moves a saved layout** (was: tiled again after each build, 12-20) | 12-22 | `CarLayout` | built |
| B4 | A car never seen before: all boxes on, tiled | 12-03, 12-20 | `Layout`, `CarLayout` | built |
| B5 | Any saved layout can be chosen for the present car | 12-20 | HUD layouts window | built, not driven since 12-22 |
| B6 | Boxes snap to the edges, never leave the screen, never change size by themselves; nothing moves by itself | 12-01, 12-14 | `Layout` | built |
| B7 | While dragging, the other boxes are plain shapes without borders | 12-14 | `Layout` | built |
| B8 | A settings window per box, changes seen at once, no restart | 12-14 | `SettingsBox` | built |
| B8a | A floating note says what the mouse is on, for every part of the HUD; never while driving | 01-02 | `HoverHelp` | built |
| B9 | Background colour and opacity per box | 12-16 | `Config::Box` | built |
| B10 | Layout mode shows only boxes that are on | 11-27 | `Layout` | built |
| B11 | The INI lists every setting, also in old files | 12-06 | `Config::AddMissingKeys` | built |
| B12 | HUD on/off is Ctrl+Shift+H and can be changed in the INI | 11-13 | `Config.h` | built |
| B13 | Insert, Delete, Home, End, PgUp, PgDn stand in for the rotaries, although ReShade uses some of them | 12-23 | `Shortcuts` | built |

## C. Wheel controls and messages

| # | Requirement | Date | Where | State |
|---|---|---|---|---|
| C1 | Two rotaries choose and change settings; a Moza KS option gives five controls | 11-12, 12-13 | `Shortcuts` | built |
| C2 | Clockwise goes down the list | 11-25 | `Shortcuts` | built |
| C3 | Two buttons held together press Escape | 12-12 | `Shortcuts` | built, not driven |
| C4 | Knobs use the keys bound in rF2 | 12-01 | `Shortcuts::KeyFor` | built |
| C5 | A box shows which wheel buttons were pressed and what they are bound to, in its own movable box | 12-19, 12-21 | `ButtonLog` | built |

## D. Speed box, pedals, braking

| # | Requirement | Date | Where | State |
|---|---|---|---|---|
| D1 | Shift light is a blue flash, no red stage (was red and blue) | 09-22 | `GearDisplay` | built |
| D2 | The shift point is set by the driver; only the timing is learned | 11-24 | `GearDisplay` | built |
| D3 | Neutral red (after 0.2 s), first gear orange | 09-22, 10-21 | `GearDisplay` | built |
| D4 | No pit entry warning, no beep there; "PIT LIMITER ON" and OVER SPEED remain | 11-23, 11-25 | `GearDisplay` | built |
| D5 | ABS detection can be switched off; in the pedal trace per car | 12-14, 12-15 | `GearDisplay`, `PedalTrace` | built |
| D6 | Braking-point beep, off by default, fixed lead of 0.3 s, only for stops that lose 50 km/h or more | 09-03, 10-29 | `BrakeCue` | built |
| D7 | Brake bias as 55F/45R with one decimal; a change shown for 10 s | 11-29, 12-15 | `FuelTyrePanel` | built |
| D8 | Lap delta bar: two colours, colour says whether it grows or shrinks | 09-05 | `LapDelta` | built |
| D10a | SB and PB delta stand still for 5 s after the line with the finished lap's result, then show the new lap | 12-30 | `LapDelta` | built |

## E. Standings, radar, map

| # | Requirement | Date | Where | State |
|---|---|---|---|---|
| E1 | Gaps are times, not distances | 09-01 | `RelativeTiming` | built |
| E2 | Table in track order, leader pinned on top and never listed twice | 11-14, 11-25 | `RelativeTiming` | built |
| E3 | First or last in a race: lapped traffic only within 10 s | 12-01 | `RelativeTiming` | built |
| E4 | Exactly "cars shown" rows, no empty band | 12-20 | `RelativeTiming` | built, one bug (HOW-IT-WORKS 8) |
| E5 | Gap box: own class only | 12-12 | `RelativeTiming` | built |
| E6 | Other classes in off-white, class column | 12-12 | `RelativeTiming` | built |
| E7 | Pit stops counted by the HUD itself; damage and penalty kind in the table | 12-12 | `PitStint`, `DamageStore` | built |
| E8 | Radar: 10 m ahead, 25 m behind, 20 m sideways; red at 4/5/10 m | 08-31 to 11-27 | `Overlay`, `Config` | built |
| E9 | Cars on the radar have their real size | 12-04 | `CarModel` | partly: packed official cars use a table |
| E10 | Map from the track's own file, middle of the road, not from recordings, not the AI line | 12-03 | `TrackAiw`, `TrackMap` | built; recording only where there is no file |
| E11 | Map colours: red and green against the chosen lap, purple only against the session's fastest; no shades (the part of the lap still ahead is fainter) | 11-18 | `TrackMap` | built |
| E12 | Map box has the track's shape; numbers in the dots | 12-17 | `TrackMap` | built; the numbers are off by default |
| E13 | Stopped cars ahead: under 40 km/h, cars within 150 m are one warning, steady, no beep | 11-23, 11-25 | `TrackAlerts` | built |
| E14 | LAST LAP notice without a sound; not in a timed race before time is up | 12-03, 12-10 | `LastLap` | built, not driven |
| E15 | Last flying lap countdown in the last 5 minutes of qualifying; from the garage, by the fastest out lap on record, with a 5 s margin | 12-13, 12-30 | `LastFlyer` | built |
| E16 | Standings only as tall as the cars in it, up to "cars shown"; no class line | 12-30 | `RelativeTiming` | built |

## F. Fuel, tyres, weather

| # | Requirement | Date | Where | State |
|---|---|---|---|---|
| F1 | Fuel green when it lasts the race, amber within one lap, red when short | 11-24 | `FuelTyrePanel` | built |
| F2 | Fuel target for a stint length, ends at the race end plus one lap | 11-16, 12-12 | `FuelSave` | built |
| F2a | Advanced fuel box shows the expected total stint length (driven + fuel lasts) | 2027-01-02 | `FuelSave` | built |
| F2b | Race length to set for practice: race fuel, stops and fuel per stop, starting on the setup's fuel; ignored in a real race | 2027-01-02 | `FuelSave`, `FuelStore` | built |
| F2c | Planned stops: the setting is the total for the race, start to end, and the box shows the stops remaining; never raised by the HUD; says what to save per lap when it does not fit; 0 = worked out | 2027-01-02 | `FuelSave` | built |
| F2d | Pit window: between which laps one stop gets you to the end, for fuel (fuel box) and for tyres (tyre wear box), with a tyre mark on the fuel bar; also in practice with a race length | 2027-01-02 | `PitWindow`, `FuelSave`, `TyreSave` | built |
| F3 | Fuel and tyre targets remembered per car | 11-28 | `CarLayout` | built |
| F4 | Tyre wear target: minutes and percent | 11-17 | `TyreSave` | built |
| F4a | Tyre wear target: choice of one box per tyre or one box per value with the tyres in its corners; laps and time remaining on one line, or one of them by choice in the second view; no repeated words; tyre life as a bar with fixed colours (red to 25 %, orange to 50 %, yellow to 80 %, green above) and a white line at the life predicted for the end of the set's time; "Target", not "Max/lap"; last lap as over / under its target | 2027-01-02 | `TyreSave` | built |
| F5 | Four circles for the tyres, F1 colours for compounds | 11-14, 12-03 | `TyreStore`, `RelativeTiming` | built |
| F6 | Wear spread as box plots in a box of its own | 12-03 | `WearSpread` | built, one bug (HOW-IT-WORKS 8) |
| F7 | Wet tyres called at 20 % wetness | 11-18 | `Conditions` | built |
| F8 | Forecast hidden while dry | 12-01 | `Conditions` | built |
| F9 | Words: "remain", not "left"; "Fuel to add" | 11-30, 12-19 | several | partly: the fuel save box still says "Race left" |

## G. Measuring

| # | Requirement | Date | Where | State |
|---|---|---|---|---|
| G1 | Performance line: only FPS, frame, CPU and GPU time by default; fixed size; one decimal | 09-23 | `Overlay` | partly: the built-in defaults also show the replay line and hide CPU and GPU time |
| G2 | CPU figure is time in ms, not percent | 09-22 | `PerfStats` | built |
| G3 | Benchmark box over the lap | 11-24, 11-25 | `Benchmark` | built |

## H. Publishing

| # | Rule | Date | State |
|---|---|---|---|
| H1 | One offline HTML guide that explains everything on screen; English only for now | 11-11, 11-30, 12-14 | rule |
| H2 | Every change is in the changelog and the guide | 11-22 | rule |
| H3 | Credit TinyPedal and CrewChief | 11-11 | built |
| H4 | The braking-point beep is the only braking help | 11-25 | rule |
| H5 | A code change is not finished until its comments and documents are updated | 12-30 | rule |
