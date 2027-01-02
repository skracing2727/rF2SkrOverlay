# Changelog

## 27.01.02.4

### Added
- **Pit window** in the advanced fuel box: the race as a bar, green from the lap where a full tank lasts to the end to the lap where the tank is
  empty, with a countdown, the litres to add if you stopped now, and a mark where the tyres reach their target wear. The tyre wear box has
  the same bar for tyres. In a race, or in practice with a race length set. Switches: `PitWindow` in `[FuelSave]` and `[TyreSave]`.
- **Floating notes**: rest the mouse pointer on any part of the HUD and a note says what it is: labels, values, bars, colours,
  columns, whole boxes, the rows of the shortcut list and the settings window. Only while you are not driving (the car stands still, or layout
  mode or the shortcut list is open). Switch: *Hover help* in the Layout banner's settings, or `[Layout] HoverHelp=0`.
- **Tyre wear target, by data**: a second view with four smaller boxes (remain, laps remain, last lap, target), each
  with the four tyres in its corners. Choose it with *View* in the box's settings window, or `[TyreSave] View=1`.
- **Tyre wear target, laps or time**: choose whether *By data* shows how long each tyre lasts in laps or in time
  (*Remain in* in its settings window, or `[TyreSave] RemainIn`, 0 laps, 1 time).
- **Race length for practice**: set the length of the race you are preparing for (*Race length* on the knob, or
  `[FuelSave] RaceMinutes` / `RaceLaps`) and the advanced fuel box shows, in practice and qualifying, the fuel that race
  needs, the pit stops and the fuel per stop, starting on the fuel in your setup. A real race uses the game's own length.
- **Planned stops** (was *Required stops*; `[FuelSave] RequiredStops` keeps its name): the number of stops you plan for the
  whole race, start to end. The fuel box sticks to it instead of raising it when the fuel is a few litres over, and
  *Pit stops remain* counts down from it. If the plan does not quite fit, it says how much to save per lap. 0 = worked out from the fuel, as before.
- **Fuel box (advanced), Stint expected**: how long this stint will be in all, the time driven plus what the fuel in
  the tank still lasts. Green when it reaches your stint target (or the race end), red when not.

### Fixed
- **Fuel box**: in the pits with the fuel already in, it still counted the old stint (*stint time up*). The new stint now
  shows as soon as fuel goes in.

### Changed
- **Gear, speed and pedal trace** stay on screen when you stand still; they used to fade away. `IdleFade` and
  `IdleFadeSeconds` in the INI do nothing any more.
- **Tyre wear target**: the words that were repeated on every line are gone, the tyre life is a bar instead of a number
  (red up to 25%, orange to 50%, yellow to 80%, green above; the white line is the life predicted to be left when the set's time is up), *Max/lap* is now called *Target*,
  and the last lap shows how far over (+) or under (-) its target it was instead of the wear itself.

## 27.01.01.1

### Added
- **Button log** (off by default): a box listing the wheel buttons you just pressed and what rFactor 2 has on
  each (*B48  Traction Control Up*, or *B17 pressed - not bound*), so an accidental TC or brake bias press does not
  go unnoticed. Repeats count on one line (*x3*); `MaxLines`, `VisibleSeconds`, `IgnoreShifts` and `IgnoreButtons`
  in `[ButtonLog]`.
- **HUD layouts window** (shortcut list, SCREEN group): reset the layout to tiled (every box on, side by side), or
  copy any saved layout onto the car you are in.

### Changed
- **Lap delta**: at the line the SB and PB numbers now stand still for 5 seconds (was 3), after every lap, then show the new lap.
  An .ini you already have keeps its value: set `[LapDelta] FreezeAfterLineSeconds=5`.
- **Layouts per car**: an update keeps the layout you saved. The first time you drive a car after it, a message names
  the boxes that are new. Every box's on/off is now per car, so trying a new car no longer brings hidden boxes back in your
  other cars. *Use a saved layout* leaves your stint length and tyre targets alone.
- **Last flying lap (qualifying)**: the time you can still wait in the garage was often far too short: the estimate before your first out lap
  was 20 to 40 s off, and one slow out lap spoiled the figure. Both fixed. Your
  ten fastest out laps per car and track are now saved, the fastest one counts, and 5 seconds are taken off as a margin while you are in the pits.
- **Layouts per car**: all numbers of a car share one layout, also when the overlay only knows the car by its entry name.
- **Track map colours**: against your personal or session best the map is now green and red only. Purple (the best anyone in your
  class has done there) shows only against the session's fastest lap; before, it could cover the green and red, mostly when alone on track.
- **Standings**: the box is only as tall as the cars in it, up to *cars shown*. The class line above the table is off by default
  (`[RelativeTiming] ShowClassLine`; an .ini you already have keeps its value).
- **Knob box, message box and wheel menus**: their place and size are now saved per car, like the other boxes.
- **New car**: the boxes start at the largest size that fits instead of the smallest.
- **Layout mode**: map rotation and the side bar sliders sit on small dark panels in a free spot; box names no longer cover
  the close buttons; no second message over the banner; room for more boxes.
- **Shortcut list**: the knob strip no longer covers it, options say *(off)*, rows without a hotkey have an empty key column.
- **Hotkeys**: `Ctrl+X` in the INI means Ctrl without Shift. Keys only count while rFactor 2 is the window in front.
- **Long messages** wrap onto two or three lines instead of shrinking.
- **Fuel box**: *Laps Left at Line* is now *Fuel Laps at Line*. **Fuel save**: rows that go by your last lap say so.
- **Brake temps** show whether they are in C or F.
- **Pedal trace**: *WindowSeconds* is now real seconds. It used to show about 1.4 times as much (10 gave about 14), so the
  lines now move faster; set 14 to get the old picture back.

### Fixed
- **Guide**: checked line by line against the program; about 70 statements and a dozen pictures corrected, and many missing details added.
- **Lap delta**: the numbers jumped about just after the line: they did not hold after a lap without a time (cut, pits), and
  shook for a few seconds because the jump from the old lap to the new one was read as time lost or won.
- **Pedal trace**: letting go of the brake was marked as ABS.
- **Wear spread**: the dot for the current lap stood still after the first lap.
- **Mini-sectors**: random red and green on fast straights.
- **Standings**: with a short table, the extra rows for lapping cars or your class leader could be left out.
- **Fuel save**, **Tyre target** and tyre wear no longer learn from the first lap of a race, which can hold all the pace laps.
- **Lap delta**: a best lap in which the car had rolled backwards was gone after a restart; no reference lap above 360 km/h.
- **Brake temps**: a lap joined halfway was shown as a whole lap.
- **Weather**: a track with *Spain* in its name got the weather of Spa.
- **Radar**: liveries with other body parts got the same car shape; a car downloaded while the game runs now gets its own shape.
- **Shortcut list**: a slider's value was lost if the list closed or scrolled while you dragged it.
- **Saving**: a failed save of a pit limit or shift point is tried again; one failed save no longer stops the others.
- **New INI**: explanations and switches for boxes that no longer exist are gone.
- **Track map**: a map placed near a screen edge no longer moves after getting out and back into the car.
- **Standings**: no more empty band at the bottom: the box is exactly *cars shown* rows tall; extra rows (cars on
  another lap close on track) take the place of the farthest cars.
- **Track map**: a track downloaded while rFactor 2 was running (from a server) got a recorded map instead of its
  own layout until the game was restarted.
- **Fuel to finish** counted too many laps in lap races led by a faster class, and in timed races that turned wet.
- **Standings**: laps left were wrong for a lapped car.
- **LAST LAP** did not show in timed races for lapped cars or slower classes.
- **Fuel save**: the red of a shortage could turn white, and *Fuel per stop* could be less than the shortage above it.
- **Fuel and tyre warnings** no longer repeat while you sit right on the limit.
- **Tyres**: the time row counts to the same limit as the laps above it; *Remain --* with 100 laps or more left.
- **Engine temps** could stay amber for a whole session after a cold start.
- **Pit limit and radar road** could stay on the previous track's when the track map was hidden.
- **Tyre lockup** and **Shift stats** disappeared when *Gear + speed* was hidden.
- **Quick chat** said *Sent* when nothing had been sent.
- **Brake temps**: the Cupra got the Porsche Cup colours. **Forecast**: one failed check wiped it. **G-force**: the last
  stint's trail stayed. Re-recording is no longer offered for maps from the track's own files.

## 26.12.19.3

### Added
- **Background colour and opacity for every box**: the boxes that had a fixed grey background (engine temps, brake
  temps, FFB strength, G-force, fuel save, tyre wear target, tyre wear spread, track conditions, session multipliers,
  benchmark, LAST LAP, DLL cost) now have `BoxColorR/G/B/A` in their INI section, also under *All settings* in the settings window. The gap box and the PB delta, which used the standings' and
  the delta bar's background, have their own (`GapBoxBackgroundColor...`, `BestBackgroundColor...`).

- **Track map**: `NumbersInDots=1` puts each car's position inside its dot: white with a black number, your own car
  black with a white number.

### Changed
- **Tyre wear target**: the header no longer says TYRES and is never wider than the four tyre boxes below it.
- **Fuel save**: *Fuel for last stop* is now called *Fuel to add* (it is the litres to put in, not the last stint's use).
- **Fuel save box** is much narrower: the bar and table are as wide as the text needs (the bar had a fixed width that
  stretched the table). *Stint target* shows the time without the laps, *Race left + 1 lap* the two times without
  the laps.
- **Track map**: the box takes the track's shape, so there are no empty bands above and below a wide circuit.

### Fixed
- **Settings window** did not open for small boxes such as the tyre wear spread, which are mostly corner squares: a
  click on a corner square without dragging now opens it too.
- **LAST LAP** came up at the start of a race with a rolling start (seen on an oval) and stayed for the whole race: the
  countdown to the green flag was taken for the race clock. Nothing is checked now until the race is under way.
- **Lap delta** showed wild numbers on the pace laps before the start. It stays empty until the green flag.

## 26.12.15.1

### Added
- **Moza KS wheel controls**, off by default and **only for the Moza KS wheel** (other wheels number their buttons
  differently). Switch it on in the shortcut list, or with `[Shortcuts] MozaKsWheel=1`. Each of the two button pairs
  and three rotaries then has a function of its own: the left stick opens one menu with six pages, left and
  right moves between them: the boxes to switch on and off, then the functions of each control. A control can also be set to
  `None`. With it off, wheel buttons work as before, and your own button numbers are kept.
- **FFB strength, upright version**, off by default: the force now as a vertical bar, and next to it how the force was
  spread over this lap, as bars that build up while you drive. A completed lap stays on as a white line. Switch it on
  with *FFB strength: vertical, with spread* in the shortcut list, or `[FfbLevel] Vertical=1`.
- **Last flying lap (qualifying)**: in the last 5 minutes the standings header shows how long you can still wait before
  leaving the garage, then the time to the line and the time to spare. Green if you can still start a flying lap, red if
  you can't. Your time from the garage to the line is measured on your out laps. `[RelativeTiming] ShowLastFlyingLap=0`
  switches it off.
- **From a tester** (their own version, adapted):
  - **Pedal trace**: shaded area under each line (`[PedalTrace] FillAlpha`, 0 = off), a thinner line for what is left
    after ABS/TC (`ResultLineThickness`), and `IdleFade=0` to keep the box on screen when stopped.
  - **Tyre temps**: carcass temperature under each tyre (`[TyreTemps] ShowCarcass`). `LiveValues=1` shows the
    temperatures right now, `ShowMeans=2` the hottest and coolest zone instead of the mean.
  - **G-force circle**: trail as a line (`TrailLine`), dot smoothing (`SmoothMs`), line thickness (`GridWidth`,
    `TrailWidth`), hide the peaks (`ShowPeakText`). The optional up/down bar now has its zero in the middle and shows
    the most in each direction (`VerticalRangeG`, `VerticalOffsetG`).
  - **Standings**: only your own class, with class positions (`[RelativeTiming] OwnClassOnly`), and 1 to 3 decimals
    (`TimeDecimals`).
  - **Fuel stint length** can be `auto`: as long as the fuel at the stint's start lasts. One click below `off`.
  - Background colours for the tyre temps, FFB spectrum and track map (`BackgroundR/G/B`).
- **Cover boxes** can be removed one by one from the shortcut list, down to none.

### Changed
- **Boxes stay on the screen**: a box's edge sticks to the screen edge when you drag it close, and no box can go past it,
  whether dragged, resized or moved with the keys. Boxes saved partly off the screen move back in by themselves.
- **Settings window**: in layout mode, click a box (without dragging it) and a window opens beside it with its settings.
  Changes show at once, without a restart, and are kept. Main settings first, *All settings* for everything, with
  sliders, switches, colours and a Reset for each. The sounds and a few map settings still need a restart or a new track.
- **ABS light**: `[GearDisplay] AbsDetection=0` (or *Abs detection* in the gear box's settings window) stops the guess from wheel brake pressure, which can light ABS when it is not working. Then only the ABS driving aid lights it.
- **Brake bias** always shows one decimal: `55.0F/45.0R` instead of `55F/45R`.
- **Clear view while dragging**: while you move or resize a box, the others are plain shapes, and borders, names and
  handles are hidden.
- **Boxes keep their size**: the shaded part always fills the whole box as you placed it, whatever it shows.
- **Knob box**: the `+2 steps` counts start again at 0 each time you get in the car from the garage.
- **Overlay off (Ctrl+Shift+H)**: it now also ignores the game's data, so it costs next to nothing while it is off. Back
  on, the stint, fuel and tyre figures start again from that moment; the session best and saved data are kept.
- **New car**: the boxes are now laid out in clean rows with nothing on top of anything, delta bar at the top. A box
  that only shows up later gets a free spot, until you move something yourself. A new car no longer switches the
  braking-point beep on.
- **Pedal trace, ABS**: the brake pressure your pedal normally gives is now learned per pedal position (by a tester), so
  cars without ABS show it by mistake less often.
- **Pedal trace, ABS per car**: rF2 does not say when ABS works, so it can still be shown by mistake. New row *ABS in pedal
  trace (this car)* in the shortcut list: on by default, remembered per car.

## 26.12.13.4

### Added
- **Pedal trace** (by a tester): each line is now one smooth, continuous line, and the ABS/TC colour fades in and out. Your throttle and brake percentages show beside the graph. INI `[PedalTrace] LineThickness` (4), `LineSmoothing` (0-8, default 2), `ValueTextSize` (30, 0 = hidden).
- **Pedal trace**: in layout mode its width and height can be set separately, with the handles in the middle of the sides.
- **Standings**: a small damage picture for every car (`[RelativeTiming] ShowDamage`), and the kind of the next penalty to serve: `DT`, `SG 10`, `DT+1` (`ShowPenaltyKind`).
- **Standings, several classes**: a class column (`ShowClass`), and cars outside your class in off-white (`DimOtherClasses`). Both are also rows in the shortcut list.
- **Other cars' penalties**: a white line for 8 s with the driver, the kind and the reason. INI `[TrackAlerts] ShowOthersPenalties`, `OthersPenaltySeconds`.
- **Radar**: each car at its own real length and width, measured from its 3D model where the game files allow (most mod cars). The official cars keep their class size. INI `[Radar] UseCarModel`; `CarOutline=1` draws the cars as their shape seen from above (off by default).
- **Escape from the wheel**: hold two wheel buttons together to press Esc in rF2. Off until you set `[Shortcuts] EscapeButton1` and `EscapeButton2`.

### Changed
- **Pedal trace**: the lockup and wheelspin marks use the ABS and TC colours. `LockupR/G/B` and `SpinR/G/B` no longer do anything.
- **Standings**: in practice and qualifying the lap column shows each car's best lap of the session.
- **Gap box**: cars of your own class only, with the place in class.
- **Fuel, timed races**: planned for the time left plus one lap.
- **Fuel-saving bar**: when the race ends before the stint you set, the target is worked out to the race end.

### Fixed
- Standings: on some online servers the order was upside down below the leader.
- LAST LAP notice: it did not come up in some timed races.
- Pit stops: rF2 misses some stops of other cars online, so the overlay now counts them too.
- Penalty kinds were missing in online races with a long car list.
- `[GearDisplay] ShowPenaltyKind=0` now also turns the kind off in the pit limit line.

### Guide
- All 9 languages: everything above, a new picture of mixed-class standings, and the quick-chat wheel buttons, which were never described.

## 26.12.06.1

### Fixed
- **Settings file:** every setting is now listed in `rF2SkrOverlayPublic.ini`. Until now the file was written once, on first start, and later settings were never added to it, so about 380 of them (such as `[GForce] ShowRingLabels` and `TrailSeconds`) could not be found. At start, any setting the file does not have yet is now added to the end of its section, under a short comment, at its default value. Your own values are never changed.

## 26.12.05.2

### Fixed
- **Layout mode** switches itself off when you leave the car, so its outlines and red close crosses no longer stay over the rFactor 2 menus.

## 26.12.05.1

### Added
- **Tyre temps**: each tyre's mean peak temperature (the average of its three bars) is shown as a small number on its outer side, so you don't need the rF2 pit menu (a tester's idea). INI `[TyreTemps] ShowMeans` (default 1).
- **G-force**: each ring now shows its g value (1g, 2g, ...) next to the right-hand cross-hair (a tester's idea). INI `[GForce] ShowRingLabels` (default 1).
- **Session multipliers** box (FUEL, TYRES & BRAKES group): the session's fuel use and tyre wear multipliers as rFactor 2 reports them (online: the server's settings). `1x` white, above 1x amber, `off` grey for 0x, `--` until the game has said. INI `[SessionMults]` `Enabled`, `CenterXFraction`, `CenterYFraction`, `Scale`.

### Fixed
- **Pedal trace**: no more false ABS/TC colouring when stopped or crawling (below about 5 km/h), e.g. rolling backwards in neutral.
- **G-force**: the CORNER and BRAKE peak numbers no longer overlap. The box is now always wide enough for both, whatever the font, with the circle centred.
- **Pedal trace**: the lines no longer shimmer while they scroll. The trace now moves by whole pixels and the points stay put relative to each other.

## 26.12.04.2

### Added
- **G-force circle** (new box, CAR & FFB group): sideways against braking/accelerating force as a dot in rings 1 g apart, amber when braking, cyan when accelerating, with a 5 s fading trail of where it has been. Underneath, `CORNER 2.1 g` and `BRAKE 1.8 g`: the peak, which jumps up at once, holds 1 s, then falls at 0.5 g/s (bright while holding). Optional up/down force bar (`[GForce] ShowVertical=1`). INI `[GForce]`: `MaxG`, `ShowTrail`, `TrailSeconds`, `PeakHoldSeconds`, `PeakDecayGPerSecond`.
- **Tyre wear spread** (new box, FUEL, TYRES & BRAKES group): each tyre's wear per lap as a box plot over the counted laps (middle half of the laps, median, whiskers, outliers, last lap as a red dot), all four on one scale, then the worst tyre on its own scale with this lap's wear so far as a dot: green on normal pace, orange 3-15 % above its median, red more than 15 % above.
- **LAST LAP notice** (races): as you cross the line onto your last lap, a big `LAST LAP` banner with a white flag for 4 s, then a small `LAST LAP` until the flag. Follows the leader (lap or time limit), so lapped cars get it on the right lap. No sound. INI `[LastLap]`; knob setting *Last lap notice*.
- **Laps-left view** for the fuel and tyre boxes (off by default): the tyre box's four numbers become laps until that tyre is down to 15 % (`TyreMinPercent`), and the fuel box's first row becomes *Laps Left at Line*: the laps the fuel lasts after this lap, so 0.0 = empty exactly at the line. Knob settings *Fuel box figure* and *Tyre box figure*; INI `[FuelTyrePanel] FuelShowLapsLeft`, `TyreShowLapsLeft`, `TyreMinPercent`.
- **Standings**: places gained or lost since the start (green/red triangle), pit stops (a box with the count; red with a running timer while in the pits; the stop's time in red for a lap after it), penalties (red square with the count), each car's front/rear tyre compounds as four small circles, and a class line above the table (`GT3   P4 / 12 in class`). Each can be switched off in `[RelativeTiming]`; `PitTimeMode` and the knob setting *Pit box time* choose pit lane time or standing time.
- **Penalty details**: the PENALTY line reads e.g. `PENALTY: STOP/GO 10 s  (Speeding In Pitlane)`, and the pit-limit reminder adds `SERVE STOP/GO 10 s` while one is due. Read from the replay rF2 records, so it needs "Record Replays" on and "Record To Memory" off; otherwise just the count. `[GearDisplay] ShowPenaltyKind`.
- **Track map from the track's own files**: the map is built from the circuit's AI path (its .aiw), following the middle of the road, so it is there from the first lap. The pit lane is drawn as a thin grey line and cars in the pits are placed on it. A recorded lap or TinyPedal's map is used only for a track without one. `[TrackMap] UseTrackAiw`, `ShowPitLane`.
- **Radar road**: the road around you drawn faintly, with its real edges as thin lines (`[Radar] ShowRoad`, `RoadAlpha`, `RoadEdgeAlpha`). Needs the track map on.
- **Pit-lane speed limit from the track file**, used when you have not set one with the knob.
- **Pedal trace**: brake line coloured where ABS works and throttle line where TC cuts; time window 3-20 s (`[PedalTrace] WindowSeconds`, knob setting *Pedal trace time*).
- **Layout mode**: a red x on each box closes it; the box being dragged gets a dark backing. A car seen for the first time starts with every box on, at its smallest, side by side (`[Layout] NewCarTiled=1`).

### Removed
- **HUD always on** (Ctrl+Shift+A, `[Shortcuts] AlwaysOn` / `AlwaysOnToggle`): the HUD now only shows while you are in the car. Left on by mistake, it drew boxes (such as the delta bar's "no session best set yet") over the rFactor 2 menus.

### Fixed
- rFactor 2 could crash while closing if the game ended without shutting the plugin down (the weather forecast thread).
- With the overlay switched off (Ctrl+Shift+H), it still reacted to the other hotkeys, wheel buttons and the knobs (including sending car-setting keys to rF2). Now a hidden overlay only listens for its on/off key.
- Pedal trace: the lines no longer show odd colours from the old outline trick.

## 26.12.02.2

### Changed
- **Relative timing** (races): when you lead, backmarkers ahead of you on track are hidden until you are within 10 s of them; when you are last, cars coming to lap you are hidden until they are within 10 s. With `RaceTrackOrder=0` the extra row for the leader behind you follows the same rule.
- **Tyre-wear target** box: `Remain 12 laps` and `Remain 0h 18m` (was `Lasts ...`): what is left from now, not the tyre's total life.
- **Source code**: the rFactor 2 SDK headers (`InternalsPlugin.hpp`, `PluginObjects.hpp`) are no longer included. `build.bat` looks for them in `RF2_SDK_DIR`, the default Steam folder, then `sdk\`; see the README.

### Guide
- All 9 languages: the changes above, a redrawn tyre-wear target diagram and corrected licence text for the SDK headers.

## 26.12.01.4

### Changed
- **Fuel box** (races) rows renamed and reordered: Current Fuel Load, Fuel Required to Finish (right under the load), Fuel Excess / Fuel Deficit (replaces the signed Fuel Delta: named by the sign, unsigned value, green when spare, red when short), Fuel Lasts (time) (was Time Remaining: how long the tank lasts at current pace, not the session clock), Fuel Lasts (laps) (was Laps Remaining), Estimated Fuel, Full Race (was Full Race Fuel).
- **Tyre-wear target** box: one box per tyre, same lines in each: `FL  Remain 87%`, `Lasts 12 laps`, `Lasts 0h 18m`, then Last lap / Average / Max per lap (replaces the corner line `Remain 87%, 12 laps, 18:00`).
- **Track conditions**: wet line reads `Wet 40%  range 0-60%` (was `Wet 40%  (0-60)`).

### Fixed
- **Tyre-wear target** box: text no longer spills outside the shading; boxes are sized for the longest text and one shaded panel sits behind the whole box, header included.

## 26.12.01.2

### Added
- **Knob settings use your rFactor 2 key bindings**: field of view, mixture, TC, TC power cut, TC slip, headlights, front/rear ARB, ABS, brake bias and seat now press the keyboard key bound in rF2's own Controls (`UserData\player\Controller.JSON`, checked every 2 s, re-read only when it changes). A non-zero INI key (`[Shortcuts] TcCutUpKey=` etc.) still wins. The knob box says `no key set` (nothing bound) or `wheel only: add key in rF2` (bound only to a wheel button; the overlay can only press keyboard keys).
- **Track conditions**: forecast tiles (time, sky icon, rain %, temperature; up to 5 points) and a wetness gauge (wets crossover band, driest-wettest band, average marker). New `[Conditions] HideDryForecast=1` (default) shows the tiles only when some point reaches 20% rain.

### Changed
- Every box reserves its biggest size when placed, so boxes no longer grow and overlap.
- The brake reaction box no longer moves itself below the standings.
- **Knob setting box** stays on screen only when knob wheel buttons are set (any Left/Right/Centre knob Prev/Next button > 0); otherwise it shows for 5 s after a knob key is used (10.5 s after the on/off list) and always in layout mode. `ShowKnobBox=0` still hides it completely.
- Standings footer: the fastest-lap driver name is cut to 14 characters, so the reserved width stays reasonable.
- "remain" instead of "left": Fuel Remaining, Time Remaining, Laps Remaining, Stint remain, Pit stops remain, `12:34 remain` in the standings header.
- Tyre-wear target box wording: `TYRES  target 70% wear  |  set 10:00 of 30:00`, Last lap / Average / Max/lap, Over target, `Remain 78%, 12 laps, 18:30`.

### Guide
- Knob key bindings explained with a diagram; rotary menus explained with a worked Moza wheel example; Linux (Steam Proton) note; forecast tiles and gauge; how to hide the knob box (`[Shortcuts] ShowKnobBox=0`).

## 26.11.30.2 (includes 26.11.25.7)

### Guide
- The guide now explains every panel, row, setting and message, is reorganised (engine temps, force feedback and Benchmark in their own logical sections), and comes in **Portuguese (Portugal and Brazil), Spanish, French, Italian, Chinese, Japanese and Arabic** too (language bar at the top of each). The translations are machine-made; the English guide is the reference.

### Changed (since 26.11.25.7)
- **Brake bias** box reads `BB 55F/45R` and shows Moved fwd / Moved back after each click, then the total change since the garage.
- **Relative timing**: in practice and qualifying the header always shows the session clock (and laps left with a lap limit); cars on your lap use rF2's own timing gap, so the standings and gap box agree.
- Fuel stint length and tyre-wear target and time are remembered **per car**.

### Added
- **Brake temperatures** box: per wheel now / last-lap min / max, columns picked in the list, colour gradient blue-green-orange-red (thresholds in `[BrakeTemps]`). Off by default.
- **Radar range** knob setting: 10, 15, 20 or 25 m ahead and behind.
- **Fuel to target** row in the advanced fuel table: litres needed to reach the stint target and how much spare or short you are.

### Changed
- Fuel box: a **Fuel start / now** row; the garage stall starts a new stint (before, only a refuel did).
- Pedal trace: force-feedback line removed; throttle and brake only.
- Radar: default rear range raised to 25 m.
- Layout mode (Ctrl+Shift+2) only shows the boxes that are turned on.
- Radar: other cars move smoothly; their positions are interpolated over a longer sample history.
- **Stopped-car warning** stays steady instead of flashing when you get close.
- **Timing tower**: the leader always stays at the top (and can show again lower down when he is lapping you), with your gap to him in his row.
- **Timing tower**: the stint laps show the stint time in brackets.
- **Shortcut list**: the cover-box count, shade and opacity sit right under the Cover boxes row.
- **Gear box**: the pit box says PIT LIMITER ON.

### Fixed
- **Radar and side bars**: cars move smoothly instead of jumping between two close positions.
- **Rotary knobs**: a clockwise turn now moves down the lists (it went up).

## 26.11.25.4

### Changed
- **Guide**: pictures of where every panel sits, the rotary menus, the advanced fuel box, the Benchmark box and the alert lines; how INI keys are named and when data is saved; a table of each panel's tuning keys.

## 26.11.25.3

### Added
- **Rotary lists can be moved and resized** in layout mode (both sides are shown while arranging).
- **Box rate + cost labels**: a shortcut-list option shows, in each box's corner, how many times a second it redraws and what it costs per frame in milliseconds.
- **Enter key** switches the highlighted item in the knob on/off list, the same as the on/off wheel button (`ElementToggleButton`), for using the knob menu from the keyboard.
- New **Benchmark box** (off by default, shortcut list -> Screen; `[Benchmark] Enabled`): FPS through each lap for present, CPU and GPU, with the last 10 laps kept, plus a live frame-time histogram (earlier laps faint behind). It warns when the GPU isn't the limit, because GPU time then includes idle time (`GpuBusyWarnPercent`, default 95).
- **Fuel per stop and required stops** (advanced fuel box): the fuel still needed is split evenly over the stops left, for about equal stints and the lightest car. `[FuelSave] RequiredStops` (0-9, or the **Required stops** knob setting) adds stops the race rules require; stops already made count against it.
- **Fuel box: simple and advanced modes** (`[FuelSave] FuelBoxMode`). Simple has no bar and needs no stint target: a
  small table of fuel and how long it lasts, at stint start and now. "Now" is red if the fuel runs out before the
  finish, amber if less than a lap is spare, green otherwise (white outside races). Advanced is the bar and its table.
- **Pit stops left** and **Fuel for last stop** rows in the advanced fuel table (litres to add at the final stop
  after the full tanks); they replace the short-lived "Fuel to finish" row.
- **Fuel box** knob setting (strategy group) to switch between simple and advanced.

- **Track alerts**: a blue **BLUE FLAG** line, a red **PENALTY** line (with a count if more than one; rFactor 2
  does not say which penalty), and full-course yellow shown by stage in amber (SC deployed, pits closed, pits open
  for the lead lap, pits open, last lap, green next lap, race halted).
- **Hint for unbound wheel buttons**: with no wheel buttons bound, the knob box and rotary lists say "Bind keys in the
  INI [Shortcuts] -- rotary encoders on your rig work best".

### Changed
- More boxes redraw below the frame rate (relative timing and gap box at 10 Hz, FFB strength, DRS, track alerts, DLL cost, cover boxes), boxes on the same rate no longer redraw on the same frame, and the fuel and tyre boxes' numbers update 5 times a second while their bars stay smooth.
- The overlay's own background threads (saving, lookups, polling) now run in Windows' efficiency mode, so on CPUs with E-cores they keep off the cores the game uses.
- Benchmark box: the percentile calculations run on a background thread in efficiency mode (E-cores) instead of the game's render thread.
- **Penalty warning**: the PENALTY line now shows for 5 seconds when a penalty arrives, then shrinks to a small red P (or P2, P3) tag on the gear box until it is served, instead of covering the road view.
- **Shortcut list easier to scan**: each group has its own colour (heading, a stripe at the left edge, the key text), each row has a small icon, and hovering a row shows a mini map of the screen with that panel's box highlighted.
- **Benchmark box** (new in this release): avg / 1% low / 0.1% low table inside the FPS graph; every frame's point stays for the lap with an outlined average line; axis breaks squeeze empty ranges; histogram in 0.01 ms steps (click it to switch to FPS in 0.1 FPS steps), marker lines up to 240 FPS, as % of frames, zoomed to the data (20 ms at most), with dotted 60/90/120/140/144 FPS lines and fading per-frame dots; FPS graph scales itself; lap averages in the legend; dots fade in 1 s; the GPU warning only shows when the GPU is not the limit.
- Guide and README now credit both open-source projects whose code was consulted: TinyPedal and CrewChief.
- HUD layouts: when the player profile can't say which car you're in, the layout now follows the car name from rF2's web interface instead of the car class, so cars in the same class no longer share a layout.
- **Radar and side bars** now use every car's live telemetry (about 50 times a second) instead of the slower timing
  feed, so other cars no longer lag about 0.2 s behind where they really are.
- **Saved data is per car model, not per class**: best lap, braking points, fuel figures, fuel and tyre profiles, pit
  limit and shift points. Two different GT3 cars no longer share one PB. A car with no file yet starts from your
  old class file, which is kept. The car model is read from rFactor 2's own web interface on your PC (port 5397);
  if that is off, the car's entry name is used.
- **Track alerts and PIT LIMIT** show even with the gear/speed panel hidden.
- **OVER SPEED** also shows in the pit lane when the pit limiter is off.
- **DRS sign** is its own panel: it shows with the delta bar off, has its own position, and its size follows only
  `[LapDelta] DrsScale` (no longer multiplied by the delta bar's Scale).
- **Pedal trace**: the after-TC / after-ABS lines are drawn faint in the same colour under your own pedal lines, so
  the electronics cutting in shows as a shadow.
- **Track map**: a saved or TinyPedal map whose length does not match the track (more than 2% off) is stretched to
  fit while a new map is recorded from your next clean lap.
- **Tyre wear target**: the set clock and lap count keep running while the panel is hidden.
- Removed the unused `[TrackMap] DeltaFullSeconds` setting and the braking-point beep's unused brake-trace
  recording (old `.brake` files are ignored).
- **Fuel-saving bar table**: "Stint target" also shows the litres per lap that stint allows, and the row
  **Fuel per lap target** shows that target and last lap's difference to it (minus = under, green; plus = over, red).
- **Gap box**: in practice and qualifying it shows the best-lap difference, in races the race interval (it used to
  show the on-track gap). Session-fastest laps show in purple.
- **Pedal trace**: the brake "after ABS" line now uses the wheels' brake pressure, so ABS cutting in shows as a gap.
- **Wheelspin** works out the driven axle per car, so front-drive and four-wheel-drive cars get the spin strip and
  speed-box tint too. `[PedalTrace] SpinAxle`, `SpinDeadzone` and `SpinFullScale` are now read from the INI.

### Fixed
- **GPU busy figure** (Benchmark box, DLL cost): the Windows GPU counter path was malformed, so GPU busy could not be read.
- **Fuel box**: before your first clean lap, a lap that included time in the pits or garage could be used as the lap time, so 'Fuel lasts', the stint laps and the pit-stop rows showed absurd numbers while stopped. Such laps are now ignored.
- Safety-car / full-course-yellow laps no longer lower the learned fuel per lap.
- Timed races: laps left (and so fuel needed) now count at your fastest clean lap, so the estimate errs a lap high, not short.
- The standings no longer freeze when the leader finishes; they freeze when you do.
- The braking-point beep now also works on your last lap after the leader finishes and under full-course yellow.
- A lap whose time rF2 voided (e.g. a track-limits cut) is no longer saved as your personal best.
- Sector yellows now show in the right sector.
- Full-course-yellow line: 'PENDING' and 'SC OUT' instead of 'SC DEPLOYED' and 'PITS CLOSED'; the resume stage no longer shows 'GREEN NEXT LAP' (it is already green).
- No false 'STOPPED' alerts from cars with no data or in the first 30 s of a session; cars not yet placed on track are left out of the radar.
- Disconnected online cars are no longer listed in the standings.
- The garage counts as the pits for fuel and stint tracking.
- Radar side bars: no flicker at the edge of the window, a short delay before clearing, none in the pit lane, and none for a car passing much faster or slower (`[Radar] SideBarMaxClosingSpeedMps`, default 12).
- **Accented letters** in driver and track names (Perez, Nurburgring) now draw as plain letters instead of vanishing.
- **File names** from track or car names in non-Latin scripts get a short code, so two such tracks no longer share
  one file. Ordinary names are unchanged.
- **Fuel to finish in timed races** (fuel bar and Fuel panel) could be up to a lap short: a timed race ends at the
  end of the lap you are on when the clock runs out, and the estimate now counts to that line. Both lap and timed
  races also count from where you are in the current lap.
- **Learning only from your own driving**: best laps, braking points, fuel use, shift points, pit limit and tyre
  wear ignore laps where the AI or a team-mate drove your car, and laps with a pit, garage or teleport moment.
- **Fuel**: lap estimates use a clean-lap pace (a lap with a stop no longer makes the figures optimistic); fuel use
  learns again in wet races and slower cars; timed races keep their figures after 0:00; the fuel table stays in the
  pit lane; a drive-through or a stop without fuel no longer restarts the stint; no green dip after each line.
- **Braking-point beep**: the braking points were placed slightly wrong (fixed); beeps fire for every point in any
  order; online "count lap but not time" laps count; no beeps in the pit lane, under yellow or safety car.
- **Radar and side bars**: cars in the garage are hidden, pit-lane cars are faint and never red; no bar for a car
  directly behind, oncoming or crossing; a car reset by the game jumps instead of gliding past you.
- **Lap delta and mini sectors**: the line hold shows the real lap result; the trend colour no longer flashes; the
  last mini sector is filled; the strip sits right on non-16:9 screens.
- **Shift cue and gear**: the cue shows in 1st gear and reacts at once; OVER SPEED really flashes faster than PIT;
  pit limit learned more reliably; the speed box no longer changes width with the digits.
- **Standings**: accented names keep their letters; lap times just under a minute no longer print as "1:60.0";
  in/out laps no longer throw the gaps off; big fields (over 64 cars) and retired cars handled.
- **Track map**: session fastest and purple work on more servers; cut laps are not recorded as the map; TinyPedal
  maps found for accented track names; retired and garage cars hidden, pit cars dimmed.
- **Tyre wear target**: only clean laps count, "Over max" shows in red, a fronts-only change keeps the rears' history.
- **Weather**: the real forecast shows rain for the right hour and no longer shows the previous track's forecast;
  engine temperatures turn amber on slow overheating.
- **Rotary knobs**: no key presses sent while you are out of the car or rFactor 2 is not in front (no more keys typed
  into Discord); "+N steps" counts only presses actually sent.
- **Frame-time stats**: CPU time and FPS read correctly (were 5-15% off); GPU time works on non-English Windows.
- **Stability**: several possible crashes and freezes fixed (long text, caught panel faults, quitting during the
  update check, failed INI saves now warned about). Hand-edited INI values read more safely ("0,8" works). The
  track-map colour buttons are no longer bound by default.

## 26.11.24.1

### Fixed
- **Black screen at startup with NVIDIA Surround** (reported by a user): the plugin no longer hooks the graphics
  while the game starts up and sets the screen mode. It starts drawing when you load into your first session, so
  nothing shows in the main menus before that.

### Changed
- **Rotary setting lists grouped** by colour: brakes and chassis, engine and TC, strategy, HUD, cover boxes, driving
  position, headlights. New **Traction control** and **Brake bias** settings (`[Shortcuts] TcUpKey/TcDownKey`,
  `BiasForwardKey/BiasRearwardKey`; brake bias shows the car's real front share). Settings whose panel is off are
  greyed out with "(panel off)". A line above each list names the wheel button that acts on it.
- **Rotary lists, knob box and messages on top** of every other panel, text included (panels' text used to show
  through them).
- **Fuel-saving bar**: the lines under it are now a clear table: stint target, stint left, how long the fuel lasts
  at last lap's use, and fuel per lap (average, and how far last lap was under or over). The target is set as soon
  as you leave the pit lane instead of a lap later.
- **Rotary lists and knob box** use the same dark grey as the other panels.
- **Tyre wear target** boxes narrower and without the empty space inside.
- **Track map**: the north arrow moved outside the box, so the track never runs through it. The **wet sections**
  colour mode is removed (it did not show the wet parts reliably).
- **Shift cue reworked**: you set the RPM you want to shift at with the new **Shift point** rotary setting (1% a
  click), and the cue learns, per gear, how early to flash so your actual shift lands there. Saved per car entry
  (`ShiftTargets\`), no longer shared by every car in a class; it starts from the old class value.
- **Icons** beside each rotary setting, in its group colour.
- **Shift cue** no longer shows in top gear. The **shift stats** box keeps its width at gear changes instead of
  jumping.
- **Rotary lists** moved to the sides of the screen (left knob left; right knob and on/off list right), smaller,
  10 lines with the sliding scroll back, fixed width, numbered and left-aligned. The knob box at the bottom is a fixed
  width with L at the far left and R at the far right.

### New
- **Update check**: at each game start the plugin asks GitHub (api.github.com) for the latest release and, if it is
  newer, says so in a message (once, in the garage, never while driving). Nothing is downloaded or
  installed. Turn it off with "Update check" in the on/off list (`[Updates] CheckForUpdates`).
- **Replay recording** in the frame-time stats box (off by default, `[FrameLatency] ShowReplay=1`): off / to RAM /
  to disk with the recording's size so far (amber from 1.5 GB, red from 1.9 GB), and the replay fidelity setting
  (Low / Medium / High / Max).
- **RAM and VRAM stats** reworded: "RAM 18.2 used, rF2 9.1, 13.8 free GB" and "VRAM 9.8 used, rF2 8.1, 6.2 free GB" (whole card, like RTSS).
- **Rotary menus**: an on/off list and two setting lists, on Home/End, Insert/Delete and Page Up/Page Down, or on
  wheel buttons set in `[Shortcuts]` (none set by default, since every wheel numbers its buttons differently; the
  guide explains how to find yours).
- **Gap box**: a small second table with the two cars ahead and two behind you in the race order, picked from the
  whole field (retired cars left out). Own position, size and on/off row in the shortcut list.
- **Your session best** (PB) in the standings footer, after the session's fastest lap.
- **HUD always on** (Ctrl+Shift+A): draws the HUD while you are not driving, e.g. riding along while a team-mate
  drives your shared car.
- **Track conditions and weather** box: slicks/wets call, racing-line wetness and rain trends, the game's own
  forecast, and an optional real-world forecast from Open-Meteo (off by default; the only part that uses the
  internet).
- **DLL cost** panel (off by default): per-panel frame cost of the plugin.
- Shortcut-list rows to switch the fuel save bar, tyre wear target, water/oil temps, FFB strength, track conditions
  and real weather on or off.
- **Stopped car warning**: a yellow line above the gear/speed boxes, "STOPPED 420 m", counting down and flashing
  inside 200 m (no sound). Stopped = under 40 km/h (in a hairpin you take that slowly yourself, also under 80% of
  your best-lap speed there). Cars within 150 m of each other are one incident, "STOPPED 420 m (3 cars)", and
  "OFF TRACK" is added when they are all beyond the track edge. Pit lane, finished cars, the start and full-course yellows are left out. Settings in `[TrackAlerts]`.
- **Yellow flag sector** ("YELLOW S2", needs local yellows on the server) and "FULL COURSE YELLOW" in the same line.
- **Pit lane limit per track**: a new knob setting, saved in `PitLaneLimits\`. With the limiter on and above it,
  the PIT box turns red and reads "OVER SPEED". Once a pit stop is requested, "PIT LIMIT 60 km/h" shows above the
  speed box until you are in the pit lane or the limiter is on (the learned limit with "~" if none is set).

### Changed
- **Pit-limiter reminder removed** (the "ENGAGE PIT LIMITER" warning and its beep, and the pit-entry learning
  behind it). The `PitEntryOffsets` folder is no longer used.
- **Pit limiter warning** is ignored while the AI is driving your car (rFactor 2 reports the limiter as on then).
- **DLL cost panel** header shows ms per frame (average and 99.9%) and % of a core.
- **Pit limiter**: the big PIT bar is gone. PIT flashes in the small ABS/TC box (green under the limit, red over,
  amber while the limit is not yet learned); gear and speed stay visible.
- **FFB spectrum**: up to 200 Hz (half the 400 Hz FFB rate), on a log frequency axis labelled at the Moza Pit House
  EQ points, drawn in log bands. New setting `[FfbGraph] BandsPerDecade` (default 5; 10 = 1/3-octave; 0 = every
  1 Hz).
- **Layout mode**: every panel, cover boxes included, resizes from any of its four corners, with the opposite corner
  held in place. The standings and gap box fill with placeholder rows so they are placed at their full size.
- **Brake bias**: shown as the front share (e.g. 56.4% Front), as rFactor 2's garage gives it; it showed the rear share before.
- **Shortcut list**: every panel and on/off option in one list, grouped (Driving, Timing, Fuel/tyres/brakes, Car & FFB, Track & weather, Screen). While open, every switched-on panel is shown at full size, with placeholder content where it has no data yet. The fuel save row is renamed "Fuel use delta bar (fuel save)".
- **Pedal trace**: lower CPU use: flat stretches of a pedal line (resting at 0% or held at 100%) are drawn as one
  segment. The lines no longer change shape as they scroll.
- **"Fuel + tyres" master switch removed**: the fuel, tyres and brake bias boxes each have only their own row.
- **Tyre wear plots removed** (row, drawing and their settings).
- **Shortcut list**: 30% smaller text, tighter rows, a dark, nearly solid background. While it is open, drag its
  title to move it and any corner square to resize it (no layout mode needed).
  Text size boxes (S / M / L) at the top of the list.
- **Riding along in a shared car**: the HUD follows your own car (the one you last drove, saved as
  `[Session] LastVehicle`) instead of mixing in every car's telemetry, which made gear, speed and the PIT warning
  jump around.
- **Standings**: the laps-since-pit column is hidden by default.
- **Stint helpers**: laps-based stint info, tyre life per corner, and a stint clock that counts only time on track.
- **Track map**: kept on the graphics card and only rebuilt when it changes, cutting its CPU cost on long tracks.
- **When files are saved**: the plugin now only writes to disk when you cross the line (only newly learned data:
  best lap, braking points, fuel and tyre profiles, pit limit, shift points, pit entry, recorded maps) or when you
  are out of the car (everything else: settings, layouts, the log), and always on a background thread. Leaving
  layout mode no longer saves on the spot: the new positions are written once you are out of the car. A game crash
  mid-stint loses only that lap's learning and the layout or setting changes made since you got in.
- **Pit stints** (laps since each car's last stop) are no longer saved to a file; after restarting the game a car
  shows "?" until it next pits.
- **Smoother frame times**: the hitches when leaving layout mode, at a beep, at a car or track change and when the
  track map's sector colours change are gone. Each frame also costs less: standings, radar, FFB spectrum, pedal
  trace and the rest of the drawing.
- **Track conditions** and **engine temps** boxes update five times a second.
- **GPU usage** in the stats line counts only rFactor 2's own GPU work, not other programs'.

### Fixed
- The frame-time stats box could overrun its memory with every extra stat switched on.
- Wheel buttons stayed dead for the whole session if the wheel was not found when the game started; the plugin now
  looks for it again every 2 s.
- A possible crash when the game resized or recreated its window.
- A possible crash when a setting changed at the moment the plugin was saving.
- Changing car could keep the previous car's per-gear shift points.

## 26.11.17.3
See the GitHub release.

## 26.11.17.2
- Braking-point beep (BrakeCue), off by default (`ShowBrakeCue=0`).

## 26.11.13.1
- First public release.
