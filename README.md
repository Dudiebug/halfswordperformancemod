# Half Sword Performance Mod

Raises frame rates in Half Sword when many armoured fighters are on screen. Nothing about gameplay, physics or
combat changes. Every performance fix is on by default; the F9 menu turns each one off.

Works on Half Sword 0.6.1.5 (Steam's default branch) and on the 0.7 open beta, with the same `winhttp.dll`.

## What it does

- **Armour follows the body directly.** In the stock game, each worn armour piece runs its own animation to copy
  the body's pose every frame. A fully armoured fighter can have twenty of them. The mod makes each piece use the
  body's bones directly, so that work disappears.
- **Tighter armour bounds.** The stock game makes each armour piece's bounds ten times too big. The mod drops that,
  so armour behind the camera can be skipped.
- **Weapons lying still stop ticking.** Every weapon in the level runs code each frame for its swing and slide
  sounds, even one asleep on the floor. The mod pauses that on weapons at rest with nothing pending, and resumes it
  the moment one moves or is picked up.
- **Dead fighters lying still stop ticking.** A corpse runs the same per-frame code as a living fighter (about a
  millisecond each). The mod pauses it once the body has settled, and resumes it the moment the body is moved.
- **Tighter body bounds.** The stock game makes each fighter's body bounds a thousand times too big, so a body is
  never skipped, even behind the camera. The mod drops that.
- **The skeleton follows the body.** Like armour, it uses the body's bones directly. The head is left as the game
  ships, since blunt hits paint and dent it.
- **Armour out of ray tracing.** Armour is left out of ray traced reflections and lighting. This saves GPU time;
  armour then shows in no reflection. `armor_ray_tracing=1` puts it back.
- **No shadows from distant armour.** Armour on fighters farther than 15 m casts no shadow.
- **Skips the game mode's empty per-frame Blueprint.** Only where it is empty, as on the 0.7 beta; where the game
  gives it work, it runs as shipped.
- **Cheaper blood, same look.** The blood snapshot each fighter keeps for saves is copied 4 times a second instead of
  every frame, and footsteps stop at the first floor vertex within 5 cm instead of searching the whole floor mesh.
  0.6.1.5 keeps no such snapshot (`HSPerf.log` says "passport copy delay not found"), so only the footstep part
  applies there.
- **Physics on more CPU threads, same result.** Physics solves each group of touching bodies on its own. The stock
  game only adds another thread for every 50 bodies, about two fighters' worth; the mod lowers that to 8 and gives
  each thread two groups, so a crowded fight is shared out among more threads. Each group is solved the same way on
  any thread.
- **Animation on more CPU threads, same result.** The mod keeps animation update, evaluation, interpolation and
  physics blending on worker threads and skinned meshes ahead in the tick queue, and has the task scheduler raise the
  priority of work something is waiting on. Only where and when the work runs changes. The first `physics:` lines
  in `HSPerf.log` show which of these the game already had.
- **Skin cache sized to the card.** The game caps the GPU skin cache at 128 MB for the whole scene; every armour
  piece past the cap is skinned again in each pass that draws it. With 8 GB of video memory or more the mod raises the
  cap to 512 MB (256 MB with 6 GB or more). Meshes look the same.
- **Still corpses' animation stops too.** Once a dead fighter has settled and its tick is paused, its limp animation
  driver pauses with it, and resumes the moment the body is moved.
- **Joint settings that did not change are skipped.** While a weapon is held, the game sets the hand and weapon
  joints' limits and drive every frame, nearly always to the values they already have. The mod skips those calls
  when the values are exactly the same; any change goes through as before.
- **Fixes a game crash on hard hits.** The game could crash at `HalfSwordUE5-Win64-Shipping.exe+0x11533B1`, often on
  a hard hit, or at `+0x373890A` / `+0x373891C`. Something joins or leaves the list the engine works through at the
  end of each frame while it is going through it. The mod replaces that walk with its own, which works from a copy of
  the list and checks each entry is still in it before using it; entries added meanwhile are handled in a second
  pass. `frame_end_fix=0` in `HSPerf.ini` turns it off; `frame_end_drain=0` keeps only the older, smaller fix (the
  loop's end check).
- **Optional: no blood or dent painting.** Off by default (blood stays); this is the game's own switch.
- **Frame times** on a key. `HSPerf.log` shows average, median, p95, p99 and worst frame times. Match the window
  number on the `perf`, `work` and `cpu` lines to compare scans and thread time for the same stretch of play.
  The CPU sampler runs in the background and reports how late it sampled. It skips incomplete intervals.
- **Blueprint profiler** (ported from HSMMod's): records which Blueprints and engine calls take the frame time.

It works together with Half Sword Multiplayer (HSMMod), HS Enhancer, UE4SS and ReShade.

## Install

1. In Steam, right-click Half Sword, choose **Manage → Browse local files**, and open `HalfswordUE5\Binaries\Win64`.
2. Copy `winhttp.dll` there, next to `HalfSwordUE5-Win64-Shipping.exe`.
3. Start the game. `HSPerf.ini` and `HSPerf.log` appear in the same folder.

On Linux or Steam Deck (Proton), also set the launch options to `WINEDLLOVERRIDES="winhttp=n,b" %command%`.
If you already have a `WINEDLLOVERRIDES` entry for another mod, put both in one, for example
`WINEDLLOVERRIDES="dwmapi,winhttp=n,b" %command%`.

To uninstall, delete `winhttp.dll`. You can also delete `HSPerf.ini` and `HSPerf.log`.

## Keys

| Key | Does |
|---|---|
| F9 | Settings menu (during a fight) |
| F10 | Frame time counters on or off |
| Ctrl + F9 | Switch fixes off or on for comparison, including the empty tick shortcut and the vertex paint override |
| Ctrl + Shift + F9 | Blueprint profiler: starts recording; press again to stop |
| Ctrl + Alt + F9 | Scheduling bench: tries thread settings against the ones in use during a fight (about 2 min) |

## Settings menu

F9 opens the menu over the game during a fight: every setting below, the counters, the compare switch and the
profiler, with a live line of frame times and counts. Click a row, or use Up / Down and Enter / Left / Right. F9 or
Esc closes it. Changes apply at once and are saved to `HSPerf.ini`. The game keeps running behind the menu, but your
fighter gets no keys or mouse while it is open.

## Profiler

Ctrl + Shift + F9 starts a capture and the same keys stop it (it records until you do); `HSPerf.log` says when it starts and stops. It writes `HSPerfProfile-<date>-<time>.txt`
(the Blueprints and engine calls by time per frame, and the frame times) and a `.json` timeline next to the game exe.
Open the `.json` in [ui.perfetto.dev](https://ui.perfetto.dev) or `chrome://tracing`.

- `bp` rows are Blueprints the engine runs (ticks, hits, animation inputs). A Blueprint calling another one is counted
  inside the caller.
- `native` rows are engine functions a Blueprint calls (traces, component and math calls).
- It does not see animation, physics or rendering on other threads.
- Frames run slower while it records (it times every call); compare rows with each other, not with an uncaptured frame.
- A level change ends the capture.
- With HSMMod installed it does nothing: use HSMMod's own profiler (Ctrl+Shift+P), which also sees Blueprint-to-Blueprint calls.

## Scheduling bench

Ctrl + Alt + F9 during a fight with 2 or more fighters tries engine settings that only change which threads do the
work and in what order (physics island groups, animation on worker threads, task priority), never what is computed.
Leave fixes on for the test. Parallel animation evaluation requires the frame-end fix to be installed.
Parallel physics blending also requires `parallel_blend_physics=1`. The log lists skipped settings.

The bench pairs each setting with the current configuration twice, in opposite orders. Each window lasts
3 seconds and leaves out the first half-second. A long stall or fewer than two fighters restarts the pair.
Loading a new level, changing settings or losing the frame-end fix stops the run. A failed console write or
a changed value also stops the run. Press Ctrl + Alt + F9 again to stop early.

The bench checks which values it still owns before restoring them. Look in `HSPerf.log` for the average
frame times and the number of completed pairs. For a full comparison, wait for ongoing armour and paint
jobs to finish after Ctrl + F9. The optional fixed physics step takes effect on the next level load.
For a repeatable comparison, keep the camera, fighter count, equipment and graphics settings the same.

## Settings (`HSPerf.ini`)

The F9 menu changes these in game. If you edit the file by hand, restart the game. `enabled`, the keys and
`log_seconds` only change on a restart. The menu writes the whole file again, so comments you add are not kept.
A file from an older version is updated on the first start: the settings whose default changed take the new default.

| Setting | Default | Meaning |
|---|---|---|
| `enabled` | 1 | 0 turns the whole mod off |
| `armor_leader_pose` | 1 | Armour follows the body's bones directly |
| `armor_bounds` | 1 | Armour drops the game's 10x bounds, so off-screen armour can be skipped |
| `shadow_trim` | 1 | Armour on far fighters casts no shadow |
| `shadow_trim_meters` | 15 | How far "far" is |
| `vertex_paint` | 1 | 0: no blood or dents painted on bodies and armour |
| `cheaper_blood` | 1 | Blood snapshot copied 4 times a second, footsteps' floor lookup stops within 5 cm (blood looks the same) |
| `idle_weapons` | 1 | Weapons lying still stop ticking until they move or are picked up |
| `corpse_sleep` | 1 | Dead fighters lying still stop ticking until something moves them |
| `armor_ray_tracing` | 0 | 0: armour is left out of ray traced reflections and lighting (saves GPU time); 1 as the game ships |
| `body_bounds` | 1 | The body drops the game's 1000x bounds, so off-screen fighters can be skipped |
| `head_leader_pose` | 1 | The skeleton mesh follows the body's bones directly (the head is left as the game ships) |
| `physics_islands` | 1 | Physics shares groups of touching bodies out among more CPU threads (same result) |
| `island_min_per_worker` | 8 | Bodies or joints one thread takes before another joins in (the game uses 50) |
| `thread_scheduling` | 1 | Animation and physics blending on worker threads, task priorities (same result) |
| `skin_cache` | 1 | GPU skin cache raised to 512 MB with 8 GB of video memory (256 MB with 6 GB); never lowered |
| `invisible_meshes` | 1 | Fighter meshes with only the invisible material cast no shadow and leave the ray tracing scene (the 0.7 beta already does this itself) |
| `corpse_anim` | 1 | A still corpse's animation driver pauses with it (needs `corpse_sleep`) |
| `unchanged_joints` | 1 | Hand and weapon joint settings set to the values they already have are skipped |
| `decal_fade` | 1 | Wound decals on a fighter fade once about a pixel across (the 0.7 beta puts them on the level instead, so none are changed there) |
| `frame_end_fix` | 1 | Fixes the crash at `exe+0x11533B1` (often on a hard hit); not in the menu, Ctrl + F9 turns it off with the other fixes |
| `frame_end_drain` | 1 | `frame_end_fix` replaces the whole end-of-frame walk (also fixes `+0x373890A` / `+0x373891C`); 0: only its end check, as in 0.7.2 |
| `corpse_still_speed` | 5 | How slow (cm/s) a corpse must be to count as lying still; a still corpse's bodies are also put to sleep |
| `shadow_cache` | 1 | Lights' shadows keep what does not move between frames (the engine's default, kept on) |
| `parallel_blend_physics` | 0 | Test: physics blending on worker threads too (needs `frame_end_fix`) |
| `helmet_hair` | 0 | Test: hair hidden under a helmet stops simulating (other fighters only) |
| `lumen_hwrt` | 1 | 0: Lumen lighting traced in software instead of hardware ray tracing (faster on some cards, looks different) |
| `lumen_probe_downsample` | 0 | 0 as the game ships; else a coarser Lumen probe grid (e.g. 32; faster, softer lighting) |
| `indoor_clouds` | 1 | 0: no volumetric clouds on the cellar, lord's hall and tavern maps (the sky is hardly seen there) |
| `marker_spheres` | 1 | The ~226 damage marker spheres on each fighter use the body's bounds instead of working out their own (same result) |
| `fixed_physics_step` | 0 | Test: physics in fixed 5 ms steps from the next level load (may feel different) |
| `skip_empty_gamemode_tick` | 1 | Skips the game mode's per-frame Blueprint when it is empty in the running game version (about a microsecond a frame) |
| `menu_key` | F9 | The settings menu key; with Ctrl the compare switch, with Ctrl + Shift the profiler (`none` for no key) |
| `overlay_key` | F10 | The counters key (`none` for no key) |
| `log_seconds` | 10 | Log frame, work and CPU windows every N seconds. Set to 0 to stop collecting these windows. Hitch and diagnostic messages still appear. |

## Building

The mod is built with [llvm-mingw](https://github.com/mstorsjo/llvm-mingw) and needs no Visual Studio. Run
`./build.sh` to build it into `build/winhttp.dll`, and `tests/run_tests.sh` to run the tests.

## License

MIT. See `LICENSE` and `THIRD_PARTY_NOTICES.md`.
