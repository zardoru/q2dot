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
HUDs, rerelease bot/monster navigation and localization.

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

For the rerelease, point `rerelease_dir` at your install. Its `Q2Game.kpf` and paks
are then mounted on top of the data in `ref/`:

```sh
... -- +set rerelease_dir ~/games/quake2 +map base1
```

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

## License

q2dot includes code from q2repro and the Quake 2 source, so it is licensed under
the GNU GPL, version 2 or later. Quake 2 game data is not included and is not free.
