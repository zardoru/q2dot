# q2dot — notes for agents

Quake 2 game DLLs running inside Godot 4.8 through a native C++ GDExtension.
Both the vanilla game3 API (`gamex86_64.so`) and the 2023 rerelease API
(`game_x86_64.so`, game + cgame) load. **q2repro is the reference implementation;
being faithful to vanilla/rerelease behaviour beats Godot idioms.** When porting,
keep the original quirks (e.g. box hulls are always CONTENTS_MONSTER) and say
in a comment where code comes from.

## Layout

```
native/CMakeLists.txt     GDExtension build (godot-cpp from tools/godot-cpp submodule)
native/src/               the engine (C++17); output -> project/bin/libq2dot.so
  q2/  shared_c/          VENDORED q2repro headers/C (GPLv2): game/cgame ABIs, pmove,
                          game3 conversion. Local changes listed in q2/shared/README.
project/                  Godot project: main.tscn, console autoload, shaders/
  project.godot           [shader_globals] fog uniforms used by every Q2 shader
tools/                    godot-cpp submodule + Godot_v4.8-stable_linux.x86_64 (untracked)
ref/   (untracked)        basedir: symlinks -> ~/.q2pro/baseq2 (data), ~/devel/q2repro
game/  (untracked)        libdir: game DLLs. baseq2/gamex86_64.so -> q2repro buildDir;
                          baseq2/game_x86_64.so = rerelease game built locally (below)
home/  (untracked)        homedir: config (q2dot_config.cfg), screenshots/
```

Paths are cvars set in `q2console.cpp` relative to the project: basedir=`ref`,
libdir=`game`, homedir=`home`.

## Build & run

```sh
git submodule update --init
cmake -S native -B native/build -G Ninja     # once
ninja -C native/build                        # -> project/bin/libq2dot.so

# from repo root; args after "--" are Quake command line
tools/Godot_v4.8-stable_linux.x86_64 [--headless] --path project -- +map base1
# an installed rerelease is found automatically (Steam here); pure vanilla:
  ... -- +set com_rerelease 0 +map base1
# or name one (user's other install, read-only):
  ... -- +set rerelease_dir /home/zardoru/apps/quake2 +map base1
# force the vanilla DLL even with rerelease data:  +set game_legacy 1
```

`rerelease_dir` mounts `Q2Game.kpf` and `<rr>/baseq2` paks over ref data.
`sys_paths.cpp` (q2repro FS_FindBaseDir + steam.c) fills it from Steam's
libraryfolders.vdf (GOG/Xbox registry on Windows) when empty, and basedir when
`ref/baseq2` is missing; `com_rerelease` 1 / 0 / -1 = rerelease / classic / off. The
installed rerelease `game_x86_64.so` links jsoncpp.so.26 (system has .27), so
build it from `ref/q2repro/subprojects/rerelease-game` (meson + ninja into
`game/build-rerelease`) and copy to `game/baseq2/game_x86_64.so`.

## Testing (there is no test suite)

Drive the game from the command line and read logs / screenshots:

- `+after <ms> "cmd; cmd"` runs commands later; `simkey <key> 1|0` presses keys;
  `quit` exits. Example:
  `+map base1 +after 4000 "simkey w 1" +after 5000 "viewpos; screenshot x" +after 5300 quit`
- Screenshots land in `home/baseq2/screenshots/`. Read them to check visuals.
- Use `--headless` for logic checks; windowed runs only for visuals, keep them short
  (the user watches them live).
- Useful: `viewpos`, `cl_showmiss 1` (prediction misses), `sv_tele x y z`,
  `sv_viewpos`, `developer 1`, `nav_stats`, `r_lightpoint x y z`, `r_stats`,
  `scr_testdamage [yaw] [dmg]`, `path`, `status`, `cmdlist`, `cvarlist`.
- Network: start a listen server in the background
  (`+set coop 1 +map base1`, or `+set dedicated 1 +map base1`), then a second
  instance with `+set name remote +connect 127.0.0.1`. `status` on the server shows
  clients, addresses and bandwidth; `net_droptest <percent>` drops unreliable sends
  on that instance to simulate loss. Kill test clients by PID, not `pkill -f`.
- Regressions to re-check after client/server changes: vanilla
  (`+set com_rerelease 0`) base1 spawns facing
  135 ("Game API: vanilla (3)"); rerelease base1 loads cgame and spawns 135;
  base1 -> base2 (`gamemap base2`) keeps input and spawns 180; walking with
  `cl_showmiss 1` gives 0 misses.

## Architecture

- **Main loop**: `q2console.cpp` (Q2Console autoload) runs Cbuf/server/client each
  Godot frame. `common.cpp`: cvars, commands, cbuf, zone (Z_TagMalloc).
- **Server** (`server.cpp`): game_import_t, SV_Trace (Godot physics broadphase +
  exact brush clipping, `physworld.cpp`), entity frames, configstrings indexed via
  `svs.csr` (`cs_remap_old` vs `cs_remap_rerelease`). Rerelease ticks at 40 Hz
  (`frame_ms` 25), vanilla 10 Hz.
- **game3_proxy.cpp**: wraps a vanilla game DLL as a rerelease one (q2repro style);
  the engine itself is rerelease-native. `usercmd_ext_t` carries upmove/impulse/
  lightlevel that the rerelease usercmd lacks.
- **nav.cpp**: port of q2repro nav.c (KEX .nav files, A*), feeds bot/monster pathing.
- **localization.cpp**: loc file + `Loc_Localize` (q2repro loc.c).
- **Protocol** (`net.h`, `msg.cpp`): our own (Q2DOT_PROTOCOL). svc 1–20 vanilla
  numbering, 21+ rerelease, because game DLLs write svc bytes themselves.
  Frames are full snapshots of raw structs (no delta yet), so both ends must be
  the same build.
- **Networking** (`net_enet.cpp`): `NetChannel` = loopback (local client) or ENet
  via Godot's ENetConnection (UDP 27910, `net_port`). Reliable data and frames share
  ENet channel 0, so a frame never overtakes earlier reliable data; frames are
  unreliable (fragmented), zstd-compressed (`net_compress`). Handshake: client
  sends `connect <protocol>` + userinfo; server answers with the gamestate or
  svc_print + svc_disconnect. `clc_move` carries the last 3 commands
  (CMD_REDUNDANCY). The server listens when maxclients > 1 (coop/deathmatch) or
  `dedicated 1` (which forces deathmatch and skips the local client).
- **Client**: `client.cpp` (parse, input, view, gun), `cl_ents.cpp` (entities;
  KEX 10 Hz animation lerp via `frame_servertime`), `cl_pred.cpp` (prediction +
  vanilla `CL_CheckPredictionError` smoothing), `cl_fx.cpp` (effects/TEs/beams),
  `cl_scr.cpp` (classic HUD/layouts for game3, damage indicators, POIs),
  `cl_cgame.cpp` (rerelease cgame from the same .so: HUD, Pmove for prediction),
  `cl_snd.cpp`.
- **Renderer** (`r_main.cpp`, `r_bsp.cpp`, `r_model.cpp`, `r_image.cpp`): Godot
  RenderingServer directly. BSP lightmaps from BSP lighting incl. BSPX
  DECOUPLED_LM; models lit from the LIGHTGRID_OCTREE when present; sky shader
  (rerelease `CS_SKYROTATE` is "rate autorotate"; autorotate 0 = fixed angle);
  fog/height fog via global shader uniforms (q2repro formulas).
- **Savegames** (`sv_save.cpp`, port of q2repro save.c): `save`/`load`/`autosave`,
  `home/baseq2/save/<dir>/` = server.ssv (engine: mapcmd, latched cvars) + game.ssv
  (`WriteGameJson`) + per level `<map>.sv2` (configstrings, portal bits) + `<map>.sav`
  (`WriteLevelJson`). `save/.current` is the running unit: `SV_Map` archives the level
  being left (`SV_AutoSaveBegin`), `map` / `*` wipe it, `SV_CheckForSavegame` restores
  a revisited level, autosave copies to `save0`. The game3 proxy wraps WriteGame/
  ReadGame files as base64 (Godot Marshalls) and only saves if the game sets
  GMF_ENHANCED_SAVEGAMES in g_features (`sys_allow_unsafe_savegames` overrides).
- Keybinds mirror into Godot's InputMap as `q2:<command>` actions.

## Conventions

- Quake coordinates in engine code; convert only at the Godot boundary.
- Prefer porting q2repro code over inventing; cite the original function name.
- Don't edit `native/src/q2/` or `shared_c/` casually: they define DLL ABIs. Record
  any change in `q2/shared/README`.
- License: vendored q2repro makes this GPLv2-derived.

## Backlog

Networking: delta-compressed frames, a real dedicated mode (no renderer/window),
server browser / `serverinfo`, rate limiting; save/load menus;
TE positions as floats; FACENORMALS; per-monster muzzleflash colours/sounds;
cgame kfont, weapon wheel, warn-ammo; brightness tuning; LightmapGI; audio leak;
sv_gotosky under the proxy.
