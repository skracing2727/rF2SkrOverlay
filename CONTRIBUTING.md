# Changing this program

**The rule: a code change is not finished until its comments and documents are updated, in the same piece of work.** That means: the comments in the file, [HOW-IT-WORKS.md](HOW-IT-WORKS.md) (problem, cause, solution, what failed), [SPECIFICATION.md](SPECIFICATION.md) if a requirement was added or changed, and the log of changes.

## Where to start reading

1. [HOW-IT-WORKS.md](HOW-IT-WORKS.md), sections 1, 2, 4 and 8.
2. `src\Plugin.cpp`: every game callback and the order things are called in.
3. `src\Overlay.cpp`, `PresentBody`: one frame.
4. One small box from start to end: `src\SessionMults.cpp` (60 lines) or `src\EngineTemps.cpp`.

Each file starts with what it is for, what goes in and out, and on which thread it runs.

## Before you change something

- Look in section 6 of HOW-IT-WORKS.md whether it was tried before, and in section 8 under "must not be changed".
- See how TinyPedal and CrewChief do it. Both are open source.
- Which thread are you on? Callback: work it out, store it under the store's lock, no files. Render thread: copy and draw, nothing slow, no files. Save thread: files.
- Text into a buffer: `_snprintf_s(..., _TRUNCATE, ...)` unless you are certain of the longest text. `sprintf_s` ended the game when it did not fit; now a handler in `Plugin.cpp` catches that, but the text is then empty.
- Keep each file's line endings as they are. No `//` comment may end in a backslash. ASCII only in the source.

## How to add a setting

1. `Config.h`: a field with its default in the right struct (a new struct also needs its global: `extern` here, the object in `Config.cpp`), with a comment (unit, meaning of 0 and negative).
2. `Config.cpp`, `Load()`: `c.newField = ReadFloat("Section", "NewKey", c.newField);`. The same variable on both sides: its address is how the settings window finds it. Use `ReadFloatClamped` if a bad value could divide by zero or hide things.
3. Text: `KeyNote()` gives the short help. If you also put it in `kDefaultIni`, use the same value as in `Config.h`. Old INI files get the key by themselves.
4. `SettingsBox.cpp`: the row appears by itself, unless the section is shared by several boxes (`[Shortcuts]` for example): then name it in `kSources`. Repeat clamps in `kLimits`; `kChoices` for numbers that are a choice; `kNeedsRestart` if it is only read at start.
   Also a line in `kSettingHelp` (`HoverHelpText.h`): the floating note for it.
5. Per car? A row in `CarLayout.cpp`: `kFloats`, `kInts` (before `AbsTrace`, which must stay last) or `kBools`.
6. On a wheel control or in the shortcut list? `Shortcuts.cpp`: see the comments at `kKnobSettingName` and `kListOrder`.

## How to add a box

1. Settings as above: `enabled`, `centerXFraction`, `centerYFraction`, `scale`; a row in `g_boxStyles` for its colour.
2. New `.h` and `.cpp` with `Draw(renderer, w, h)`: return if off; `RenderThrottle`; work out the *biggest* size the box can get; `Layout::Register(...)` with it; draw the background at that size. In `Layout::Preview()` draw sample values, or it cannot be placed.
3. Its floating notes: in `HoverHelpText.h` one line for the box (empty `match`) and one per label; `Renderer::NoteArea` for parts without text.
4. Add the `.cpp` to `build.bat`. No comment lines inside that long command.
5. `Overlay.cpp`, `PresentBody`: `{ DRAWN("Name"); NewBox::Draw(g_renderer, sw, sh); }`.
6. Data: `Init` in `Startup`; feed it in the right callback; clear it in `EndSession` and `RestartAfterHudOff`. If it saves something: a `FlushIfDirty`, called in `PersistPass`.
7. `CarLayout.cpp`: place and scale in `kFloats`, with the box's name on screen in the X row (without it the box is not announced or moved clear in old layouts), on/off in `kBools`. This is what lets old layouts keep their places.
7. `Shortcuts.cpp`: the on/off row: `kListOrder`, the switches that give its label, state, toggle and "off" text, `ListKindFor` and `ListKindBox`, `PanelListCode` (else no close button in layout mode) and `kExtra` in `ShowAllPanels` (else a new car does not switch it on).
9. Room for 64 boxes in `Layout.cpp` and `LayoutSpot.h` (raise both together), but the vertex table (`VertexTally` in `Overlay.cpp`) has 32 places and is full or nearly full: raise it first. The table of box costs has 48, that of all timed parts 64 (`Profiler.cpp`).
10. "Use a saved layout" copies every per-car value from the other car except the few named in `CarLayout.cpp`, `OnChoose`: add a number there if it should stay with its own car (that loop covers `kFloats` and `kInts`, not `kBools`).

## Build and test

`build.bat`; see section 3 of HOW-IT-WORKS.md. Close the game before copying the DLL.

There are no automatic tests. After a change:

- drive a few laps, leave the car and come back, start a new session;
- open layout mode: is every box still where it was?
- a car never driven before, and one with an old layout;
- switch the HUD off and on;
- read the log for lines that say something failed;
- look at "DLL cost" in the HUD: the whole HUD should stay near 0.2 ms a frame.

Write down what you tested *and what you did not*.

## Before you send a change

- One subject per change. Say what you tested in the game.
- A line in `CHANGELOG.md`; if it can be seen on screen, the guide too.
- No braking help other than the existing beep: that is a decision of the author.
- No SDK headers in a commit (`.gitignore` names the two files for that reason).
