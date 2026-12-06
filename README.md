# ueshm — headless Unreal Engine driver over shared memory

`uectl` launches Unreal Engine 5.8 and drives it through one named shared-memory region. The engine side is the `UEShmBridge` plugin. Targets macOS, Windows, and Linux.

The binary speaks protocol version 2. Bulk is split: the tool may write the low half, and `DUMP` and `QUERY` write the high half. `uectl step` and `--sync` set sync. `--window` drops `-nullrhi` and `-unattended` and shows the HUD. Headless runs keep both. `docs/protocol.md` owns the layout.

## Architecture

The tool creates the region and the child. The plugin only opens the region. Byte offsets and orders are in `docs/protocol.md`.

```
 uectl (CLI, plain C++17)                    UE process (-nullrhi, game mode)
 ┌──────────────────────┐   shared region    ┌───────────────────────────┐
 │ launch / terminate   │  ┌──────────────┐  │ `UEShmBridge` plugin      │
 │ send cmd ───────────────► cmd ring     ├──► game thread drains cmds   │
 │ read reply ◄────────────── rsp ring  ◄────── executes on game thread  │
 │ read bulk data ◄────────── bulk area ◄────── writes results           │
 └──────────────────────┘  └──────────────┘  └───────────────────────────┘
```

## Docs

| Doc | What it owns |
|---|---|
| `docs/protocol.md` | Header, rings, records, orders, bulk, fences |
| `docs/tool.md` | `uectl` commands, launch flags, timeouts, cleanup |
| `docs/plugin.md` | Module startup, the ticker, and the version-2 timestep and HUD |
| `docs/build.md` | CMake, the five tests, the plugin build, CI, failed runs |
| `WINDOWS.md` | Windows install and the Visual Studio debugger |
| `docs/milestones/M1.md` | Milestone 1: each step, what it refused, and the run that checked it |
| `docs/milestones/M2.md` | Milestone 2: the session library, the game binder, and the plan for each step |
| `docs/keynote/m0`, `docs/keynote/m1` | Slides for each milestone. `make` in that directory builds the PDF |

## Build and run

CMake builds `uectl`, the programs under `demo/`, and the tests. It does not build the plugin. Unreal does not compile a missing module under `-unattended`, so build the plugin once before any engine command. Commands, generators, and CI are in `docs/build.md`.

`./build.sh` builds the tool and the plugin, and finds the engine when `--engine` is not given. `./test.sh` builds the tool and runs the tests. Both also run in Git Bash on Windows. Their flags and the engine search are in `docs/build.md`.

Tool and tests, from the repo root:

```
cmake -S . -B build && cmake --build build && ctest --test-dir build
```

On Windows the Visual Studio generator defaults to Win32, and `shm_win.cpp` is 64-bit:

```
cmake -S . -B build -A x64
cmake --build build --config Release
ctest --test-dir build --output-on-failure -C Release
```

`uectl` is `./build/uectl`, or `build\Release\uectl.exe` on Windows. The five tests are `shm_two_process`, `ring_empty`, `ring_full`, `ring_wrap`, and `ring_stress`.

Plugin, with `<UE>` as the engine root and an absolute path to the project:

```
"<UE>/Engine/Build/BatchFiles/Mac/Build.sh" UnrealEditor Mac Development -Project="<abs>/project/ueshm.uproject" -WaitMutex
"<UE>/Engine/Build/BatchFiles/Linux/Build.sh" UnrealEditor Linux Development -Project="<abs>/project/ueshm.uproject" -WaitMutex
"<UE>\Engine\Build\BatchFiles\Build.bat" UnrealEditor Win64 Development -Project="<abs>\project\ueshm.uproject" -WaitMutex
```

Run, again with an absolute project path:

```
./build/uectl demo --engine "<UE>" --project "<abs>/project/ueshm.uproject"
./build/uectl step --dt 0.1 --count 10 --engine "<UE>" --project "<abs>/project/ueshm.uproject"
./build/uectl step --dt 0.1 --count 10 --window --engine "<UE>" --project "<abs>/project/ueshm.uproject"
./build/uectl ping --engine "<UE>" --project "<abs>/project/ueshm.uproject"
./build/uectl exec "stat fps" --engine "<UE>" --project "<abs>/project/ueshm.uproject"
./build/uectl launch --engine "<UE>" --project "<abs>/project/ueshm.uproject"
```

The programs under `demo/` link the same session library:

```
./build/demo_ping --engine "<UE>" --project "<abs>/project/ueshm.uproject"
./build/demo_timestep --engine "<UE>" --project "<abs>/project/ueshm.uproject"
./build/demo_timestep --count 10 --engine "<UE>" --project "<abs>/project/ueshm.uproject"
./build/demo_meshes --engine "<UE>" --project "<abs>/project/ueshm.uproject"
./build/demo_meshes --count 300 --engine "<UE>" --project "<abs>/project/ueshm.uproject"
```

`demo_ping` prints the same `pong` line as `uectl ping`. `demo_timestep` opens a window and prints `step <frame> dt <dt> sim <seconds>` per step until Ctrl-C, or for `--count` steps. Either stop sends `QUIT` and exits 0. `demo_meshes` opens a window with a cube, a cylinder, a sphere, and a cone that comes and goes under an orbiting camera, and prints `entities <n> step <frame>`. With `--count` it ends with `queried <n>` once the engine's snapshot matches the tool's table. Each program's flags and lines are in `docs/tool.md`.

`--map` defaults to `/Engine/Maps/Entry`. `demo` prints `spawned 1000` and exits 0. `step --dt 0.1 --count 10` prints `stepped 10` and exits 0. `step` with `--window` prints the same line; the window shows a HUD whose frame line reaches 10 over the row of unlit cubes. `docs/plugin.md` has what the capture showed. `ping` prints `pong <nonce>`. `exec` prints `ok 1`. `launch` prints the shared-memory name and waits until the process exits. The engine log contains `ueshm ready`.

`demo` exits nonzero if the ready wait exceeds 60 s, a reply exceeds 10 s, the process crashes, `spawned != 1000`, or a position check fails. The engine demo has been run on macOS. CI runs the C++ tests on Linux, macOS, and Windows. Those runners do not install the engine.

What each command sends, and what the session does on failure, is in `docs/tool.md`.

## Failed runs

- A relative `.uproject` is resolved from `Engine/Binaries/<platform>/`, not from the shell's current directory.
- Launching before the plugin is built fails under `-unattended`. The editor will not compile the missing module.
- On macOS, a relink can leave `project/Binaries/Mac/UnrealEditor.modules` naming an older `libUnrealEditor-UEShmBridge-*.dylib` than the one just linked. The editor loads the old plugin. Delete `UnrealEditor.modules` and `UnrealEditor.target` in that directory and rerun the plugin build.

Host limits that sit next to those (POSIX name length, Windows handle lifetime, Linux `/dev/shm`) are in `docs/build.md`.
