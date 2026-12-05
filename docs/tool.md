# uectl

`uectl` is a C++17 process. It creates the shared region, publishes the header, starts Unreal, and polls. The layout it publishes is `docs/protocol.md`. This file owns the commands, the launch line, the timeouts, and cleanup.

The binary is `./build/uectl`, or `build\Release\uectl.exe` on Windows.

## Session library

`tool/session.h` and `tool/session.cpp` are the `session` library. `uectl` links it, and so does every program under `demo/`. `tool/main.cpp` is only the CLI for `launch`, `ping`, `exec`, `demo`, and `step`.

The library owns:

- `TakeSessionArg` and `ParseSessionArgs`: `--engine`, `--project`, `--map`, `--window`, `--cmd`, and `--count`. The rules are in Arguments below. `uectl` passes its own flags (`--sync`, `--dt`, the `exec` words) through `TakeSessionArg` and parses the rest itself.
- `Session::Start`: the editor path, the absolute project path, region create, `InitRegion` with the caller's `flags`, the launch line, and the ready wait. It prints the failure line and returns false.
- `Session::Request`: assigns the next id, pushes, and polls for the reply with that id under the reply budget.
- `Session::Quit`: `QUIT`, its `ACK`, and the exit wait.
- `Session::WaitExit`: the unbudgeted exit wait that `launch` uses.
- `Session::Loop` and `Session::Finish`: the stepping loop and its stop reasons, below.
- The destructor in Cleanup below.

The polling, the budgets, the failure lines, and the cleanup in this file are the library's. A program under `demo/` gets the same lines from the same code.

### Stopping a loop

`Loop` calls the program's step for n = 1, 2, and so on. It stops for one of four reasons:

| Reason | When | Then | Exit |
|---|---|---|---|
| count | `--count N` was given and N steps have run | `QUIT`, as in Commands | 0 |
| signal | SIGINT or SIGTERM on POSIX, or a Ctrl-C, Ctrl-Break, or close event on Windows | `QUIT` | 0 |
| child exit | a request saw the editor exit, for example after its window was closed | nothing is sent | 0 for status 0. Otherwise `editor exited <code>` and 1 |
| failure | a step printed its failure line | nothing is sent | 1 |

Without `--count` the loop runs until a signal or a child exit. A `QUIT` that fails or an editor that then exits nonzero prints the same lines as Commands and exits 1.

The handler only sets a flag. `Loop` checks it before each step, so a step already sent is still answered first, and the loop then sends `QUIT`. A program asks for this with `Session::Start(opt, flags, true)`. That installs the handler before the launch and starts the editor in its own process group (`CREATE_NEW_PROCESS_GROUP` on Windows), so a terminal Ctrl-C reaches the tool and not the editor. `uectl` does not install the handler. Its editor stays in the terminal's group, and a Ctrl-C ends both.

## Arguments

```
uectl launch|ping|demo --engine <root> --project <uproject> [--map <map>] [--sync] [--window] [--cmd]
uectl step --dt <seconds> --count <n> --engine <root> --project <uproject> [--map <map>] [--window] [--cmd]
uectl exec <command> --engine <root> --project <uproject> [--map <map>] [--sync] [--window] [--cmd]
```

`--engine` and `--project` are required. `--map` defaults to `/Engine/Maps/Entry`. `exec` joins its remaining non-option arguments with spaces and sends that string. A missing command, an unknown subcommand, a stray argument, or `step` without both `--dt` and `--count` prints usage and exits 1. `--count` has to be at least 1. `--window` and `--cmd` are accepted on every subcommand.

`--engine` is the directory that contains the editor binary. The default launch uses the first of these that exists:

- `Engine/Binaries/Mac/UnrealEditor.app/Contents/MacOS/UnrealEditor`
- `Engine/Binaries/Win64/UnrealEditor.exe`
- `Engine/Binaries/Linux/UnrealEditor`

`--cmd` uses the first of these that exists:

- `Engine/Binaries/Mac/UnrealEditor-Cmd`
- `Engine/Binaries/Win64/UnrealEditor-Cmd.exe`
- `Engine/Binaries/Linux/UnrealEditor-Cmd`

On macOS, a binary whose path does not contain `.app/Contents/MacOS/` is a console executable, so the default launch uses the app bundle. `UnrealEditor-Cmd` cannot become the key process, so a `--window --cmd` window does not come forward. The app bundle can.

The project path passed to the editor is `std::filesystem::absolute` of `--project`. A relative `.uproject` handed to the editor itself is resolved from `Engine/Binaries/<platform>/`, not from the shell. Pass an absolute path on the command line anyway. That is the path the editor records, and it is the path that shows up in failures.

## Launch line

After the region is created and `InitRegion` has returned, the child is:

```
UnrealEditor <project> <map> -game -nullrhi -unattended -nosplash -nopause -nostdout -ExecCmds=t.IdleWhenNotForeground 0 -ShmName=<logical name>
```

`--cmd` uses `UnrealEditor-Cmd` and passes `-stdout`, which puts the engine log on the tool's terminal. The default launch passes `-nostdout`. Linux writes the log to the terminal unless `-nostdout` is set.

`--window` removes `-nullrhi` and `-unattended`, and leaves `-game`. It also passes `-windowed -ResX=1024 -ResY=768`. The engine default is windowed-fullscreen at the desktop size, so those three keep the client at 1024 by 768. Headless `demo` and headless `step` do not pass `--window`, and they keep both flags. A macOS `UnrealEditor-Cmd` window did not come forward with `-unattended` or without it. The app bundle is the launch that can become key.

`-game` is required. The plugin becomes ready only for a Game or PIE world, and commandlets exit on their own. `-nullrhi` disables the renderer. The logical name is the one just created. The editor path and the project path are absolute.

Every launch passes `-ExecCmds=t.IdleWhenNotForeground 0`. The cvar is cheat, so this is an exec and not a project ini. What a value of 1 would skip is `docs/plugin.md`.

Sync does not change this line. `uectl step` sets `flags` bit 0 before `magic` is published. `ping`, `exec`, `demo`, and `launch` leave it clear unless `--sync` is passed.

## Polling

The tool sleeps 10 ms between checks. Every check, including the wait for `ue_ready` and the wait for process exit, relaxed-increments `tool_heartbeat`.

Two budgets, both fatal when exceeded:

| Wait | Budget | Failure text |
|---|---|---|
| `state == 1`, or process exit after `QUIT` | 60 s | `ready timeout` or `editor hung` |
| one ring push, or one reply with the expected id | 10 s | the command's own failure line |

If the child exits during a wait, the tool prints `editor exited <code>` and returns 1. A push that cannot find room retries until the reply budget expires. A popped reply with the wrong id is ignored and the wait continues.

Ids start at 1 and increase by 1 for each request, including `QUIT`.

## Commands

`launch` prints the logical name, flushes stdout, and polls until the child exits. It sends nothing. Exit 0 only if the child exits 0.

`ping` sends nonce `0x55aa55aa55aa55aa`. It requires `PONG` with that nonce and a payload of 8 bytes. It prints `pong <hex>` and then `QUIT`.

`exec` sends the command text as `CONSOLE`. The text must fit in 1024 bytes. It requires `ACK` with `u32` value 1, prints `ok 1`, and then `QUIT`. Value 0 is `exec rejected`.

`demo` runs, in order:

1. `PING` with the same nonce as `ping`. A mismatch is `ping nonce`.
2. `CONSOLE` `stat fps`. Anything other than `ACK` value 1 fails.
3. `SPAWN` with count 1000 and spacing 100. `spawned` must be 1000.
4. `DUMP`. `DONE.bytes` must be `4 + 1000 * 12`, and that must fit in the engine half. The blob's count must be 1000. Actor `i` must satisfy `|x - i * 100| <= 0.01` and `y == z == 0`. `demo` does not write the tool half.
5. `QUIT`.

It prints `spawned 1000`. The position check is the acceptance test for the bulk fence: the tool reads the engine's bytes only after `DONE`.

`step` sets sync and is the command that exercises it. Acceptance values are `--dt 0.1 --count 10`. After `ue_ready` it:

1. `SPAWN` with count 1000 and spacing 100. `spawned` must be 1000.
2. Writes `100.f` at the first four bytes of the tool half. It never writes the table at byte 64, so every step stays on the speed path.
3. Sends `--count` steps of `--dt`. Each reply must be `STEP_ACK` whose `frame` is the step index starting at 1, whose `speed` is `100.f`, and whose `frame` matches the header. `dt <= 0` or `dt > 1` comes back as `ERR` and the tool prints `step failed`.
4. `DUMP`. The byte count and the actor count match `demo`. With `want = i * 100 + count * speed * dt` computed in double, actor `i` must satisfy `|x - want| <= 0.01 + |want| * FLT_EPSILON` and `y == z == 0`. The second term covers the `f32` rounding `DUMP` applies. Above 2^18 cm, half an `f32` step is already larger than 0.01.
5. Prints `stepped <count>`, then `QUIT`.

A bad frame prints `step frame`. A bad speed prints `step speed`. Spawn, dump, quit, and exit failures use the same lines as `demo`.

`--window` on `step` sends the same orders with the renderer left on. Between steps nothing moves. A step moves the actors by `speed * dt`, and the HUD frame line counts it. `launch --window` sends nothing and shows the idle world until the process exits. The HUD, the cube, and what the window shows today are `docs/plugin.md`.

`--sync` on `ping`, `exec`, `demo`, and `launch` sets the same bit and does not send `STEP`. Those commands still get their replies from the idle drain. `demo --sync` still expects the spawn positions, because nothing stepped. `demo` without `--sync` does not set the bit and does not write the tool half.

`QUIT` requires an `ACK`. The tool then waits up to 60 s for exit code 0.

## Demo programs

Each file under `demo/` is one `main` over the session library. None adds an order. The binaries are `./build/demo_<name>`, or `build\Release\demo_<name>.exe` on Windows. Each takes the session flags, prints its usage line on anything else, and exits 1 there.

`demo_ping` is headless. It sends `PING` with the nonce `uectl ping` uses, `0x55aa55aa55aa55aa`, requires `PONG` with that nonce and an 8-byte payload, prints `pong <hex>`, and sends `QUIT`. It refuses `--count`. Its failure lines are the ones `ping` uses.

`demo_timestep` sets sync and always launches with `--window`. Passing `--window` changes nothing. Each step writes `100.f` at tool-half byte 0, then sends `STEP`. `dt` walks 0.1, 0.2, and so on up to 1.0, then starts again at 0.1. Each reply must be `STEP_ACK` whose `frame` is the step index, whose `speed` is `100.f`, and whose `sim_time` equals the tool's own sum of the `dt` it sent. After each step it prints:

```
step <frame> dt <dt> sim <seconds>
```

`dt` has one decimal and `sim` three. It sends no `SPAWN`, so nothing moves. The HUD's `sim_time` line follows the printed `sim`. It stops by the rules in Stopping a loop. Failure lines are `step failed`, `step frame`, `step speed`, and `step sim`.

`demo_meshes` sets sync and always launches with `--window`. `dt` is fixed at 1/30. The tool owns the scene and writes it as an entity table. The layout is `docs/protocol.md`. It never writes byte 0, so every ack's `speed` is 0.

| Id | Shape | Motion |
|---|---|---|
| 1 | cube, red | on X at 120 cm/s along y = -250, turning back at x = ±300 |
| 2 | cylinder, blue | at the origin, 90 degrees per second in yaw |
| 3 | sphere, green | orbits the origin at radius 350, z = 100, 0.6 rad/s |
| 100 + k | cone, yellow | added at step 120k, at radius 200 and z = 150, removed at step 120(k+1) |

The camera orbits the origin at radius 900 and height 400, one revolution a minute, aimed at the origin, with `camera_valid` set. Each step integrates the scene, writes the records and then the prefix, and sends `STEP`. The reply must be `STEP_ACK` whose `frame` is the step index. After each step it prints:

```
entities <n> step <frame>
```

`n` is 3 until step 120 and 4 from then on. With `--count`, after the last step it sends `QUERY`. `DONE.bytes` must be `4 + n * 64`. The count must be `n`, and each record, in id order, must match the last table's `id`, `shape`, and `rgba`, with each position within 0.01 cm and each rotation within 0.01 degrees after both are wrapped into (-180, 180]. It prints `queried <n>`, then sends `QUIT`. A run stopped by a signal or by the editor exiting does not query. Failure lines are `step failed`, `step frame`, `query failed`, `query size`, `query count`, and `entity <id> at <x> <y> <z> rot <p> <y> <r>`.

## Cleanup

The session owns the region and the child. If the process returns while the child is still alive, the destructor `SIGKILL`s it (TerminateProcess on Windows) and waits. It then release-stores `state = 2`. The region destructor unmaps and, on POSIX, unlinks the object. Windows drops the mapping when this last handle closes.

A failed ready wait, a failed reply wait, or a crashed child takes the same path: the error is printed, `main` returns 1, and the destructor cleans up. A POSIX crash can still leave a name behind if the process is killed from outside. The next `Create` of that same name unlinks it first. Names are random, so the stale object is reclaimed when that name is reused, not when a later run picks a new one.
