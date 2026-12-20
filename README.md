# q2dot

Quake 2, running inside Godot 4.8.

q2dot is a Quake 2 engine written as a native C++ GDExtension. It loads real Quake 2
game libraries — both the classic 1997 game API and the 2023 rerelease (with its
client game/HUD) — and runs them with Godot doing the rendering, physics broadphase,
audio and input. The aim is to play like vanilla Quake 2, quirks included;
[q2repro](https://github.com/Paril/q2repro) is the reference implementation.

What works: single player, coop and deathmatch over the network (listen or
dedicated servers over ENet), BSP rendering with lightmaps, alias models, sky, fog,
lasers, particles and dynamic lights, client prediction, the classic and rerelease
HUDs, rerelease bot/monster navigation and localization, and savegames.

Linux only for now.

## You need

- Godot 4.8 (`Godot_v4.8-stable_linux.x86_64`), put in `tools/`
- CMake ≥ 3.22, Ninja and a C++17 compiler
- Quake 2 game data (`pak0.pak` etc. in a `baseq2` folder)
- A Quake 2 game library: a vanilla-API `gamex86_64.so` (e.g. built from
  q2repro) and/or a rerelease `game_x86_64.so`

## Build

```sh
git clone --recurse-submodules <this repo>
cd q2dot
cmake -S native -B native/build -G Ninja
ninja -C native/build          # -> project/bin/libq2dot.so
```

## Set up

q2dot looks for its files next to the Godot project:

```
ref/baseq2/        game data (pak files)       — a symlink to your Quake 2 baseq2 is fine
game/baseq2/       game libraries (gamex86_64.so and/or game_x86_64.so)
home/              config and screenshots (created on first run)
```

An installed Quake 2 is found on its own, as q2repro does: Steam (native or Flatpak,
on Linux, macOS and Windows), and GOG or the Xbox app on Windows. Its rerelease
`Q2Game.kpf` and paks are mounted on top of the data in `ref/`, and if `ref/` has no
`baseq2`, the install's classic data is used instead, so with Steam's Quake 2 you
can skip the `ref/` step. `+set com_rerelease 0` plays classic Quake 2 only;
`-1` turns detection off. Or name the rerelease install yourself:

```sh
... -- +set rerelease_dir ~/games/quake2 +map base1
```

The installed rerelease's game library is a Windows DLL on Steam/GOG, so on Linux you
still need a `game_x86_64.so` in `game/baseq2/` (build it from q2repro's
`subprojects/rerelease-game`).

If you have both game libraries, the rerelease one is used; `+set game_legacy 1`
forces the classic one.

## Play

```sh
tools/Godot_v4.8-stable_linux.x86_64 --path project -- +map base1
```

Everything after `--` is a Quake command line. The console is on the `` ` `` key and
takes the usual Quake commands and cvars (`map`, `bind`, `fov`, `sensitivity`, …).

## Multiplayer

```sh
# host and play (listens on UDP 27910)
... -- +set coop 1 +map base1          # or: +set deathmatch 1 +map q2dm1

# dedicated server (no local player; always deathmatch unless coop is set)
tools/Godot_v4.8-stable_linux.x86_64 --headless --path project -- +set dedicated 1 +map q2dm1

# join
... -- +connect 192.168.1.20           # or type: connect host[:port]
```

`status` on the server lists players and bandwidth. `net_port` changes the port.
Both ends must run the same q2dot build — the protocol isn't stable yet.

## Saving

`save <name>` and `load <name>` (single player and coop), stored in
`home/baseq2/save/<name>/`. Levels you leave are kept, so coming back to one in the
same unit finds it as you left it, and every level change autosaves to `save0`.
With the classic game library this needs one that writes portable saves (q2repro's
does; the original 1997 one doesn't, so it's refused).

## Credits

q2dot stands on other people's work:

- **[Quake 2](https://github.com/id-Software/Quake-2)** by id Software, released under
  the GPL. The game API, protocol and much of the engine logic follow it.
- **[Quake 2 rerelease game source](https://github.com/id-Software/quake2-rerelease-dll)**
  by id Software and Nightdive Studios: the 2023 game/cgame API.
- **[q2repro](https://github.com/Paril/q2repro)** by Paril, built on
  **[Q2PRO](https://github.com/skullernet/q2pro)** by Andrey Nazarov (skuller). The
  vendored headers and C sources under `native/src/q2/` and `native/src/shared_c/`
  (game ABIs, player movement, game3 conversion) come from it, and much of the engine
  is ported from it: the game3 proxy, savegames, navigation, localization, client
  effects, view blends and more. Ported code names its original function.
- **[Godot Engine](https://godotengine.org)** and
  **[godot-cpp](https://github.com/godotengine/godot-cpp)** (MIT), which also bring
  [ENet](http://enet.bespin.org) and [Zstandard](https://facebook.github.io/zstd/) for
  networking.

## License

q2dot includes code from q2repro and the Quake 2 source, so it is licensed under
the GNU GPL, version 2 or later. Quake 2 game data is not included and is not free.
