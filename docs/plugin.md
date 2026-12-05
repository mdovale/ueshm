# UEShmBridge

Runtime module inside the Unreal process. It opens the region the tool created and runs the orders in `docs/protocol.md`. This file owns startup, which thread pops the ring, and the version-2 timestep and HUD. It does not restate field offsets.

`UEShmBridge.uplugin` loads the module `PostEngineInit` on Win64, Mac, and Linux. Engine version is 5.8. The module depends on Core, CoreUObject, and Engine. `UEShmBridge.Build.cs` adds `common/` at the repo root to the include path. The module cpp includes `shm_posix.cpp` or `shm_win.cpp`, so Unreal Build Tool compiles that same file the tool links. One source, two builds.

The project is content-only. `project/ueshm.uproject` sets `AdditionalPluginDirectories` to `../plugin` and enables `UEShmBridge`.

## Startup

`StartupModule` reads `-ShmName=`. With no name it returns and registers no ticker. Opening the project in an editor session without that argument does nothing.

With a name, it `ShmRegion::Open`s the logical name. Failure logs `open failed` and registers no ticker. Success registers an `FTSTicker` on the core ticker.

`ShutdownModule` removes the ticker if it was registered, and clears the custom timestep if this session installed one.

## Tick

The ticker runs on the game thread. In free-running mode it runs after that iteration's world tick. `LaunchEngineLoop` ticks the world inside `UGameEngine::Tick`, redraws, and only then calls `FTSTicker::Tick`. A command popped there is visible to world tick N+1. `demo` never inspects the world until `DUMP`, which is a later command, so that delay is outside what the tool checks. Sync mode does not pop here. The custom timestep pops before the world tick.

Each callback:

1. Records a render-rate sample: the wall-clock time since the previous callback. The callback runs once per engine loop, idle or stepped. The average is the render rate in the HUD section.
2. Acquire-loads `magic`. If it is not `UESH`, or `version` is not 2, returns and stays registered. The header is not published yet, or it is the wrong layout.
3. Relaxed-increments `ue_heartbeat`.
4. On the first matching header, sets `t.IdleWhenNotForeground` to 0. The default is already 0. The cvar is cheat, so a project ini entry is refused and only the engine's `ConsoleVariables.ini` may set it that way. If the value were 1, an unfocused `-game` process would skip the world tick after `STEP` had been consumed, and the end-of-frame ack would report a tick that did not happen.
5. If sync is set and the timestep is not installed yet, creates `UShmTimeStep` and calls `UEngine::SetCustomTimeStep`. This is not an ini class, so a free-running launch does not take the clock.
6. Looks for a `UWorld` of type Game or PIE. Editor worlds do not count.
7. On the first such world, loads the four shape meshes and the unlit material when the process can render, then release-stores `state = 1` and logs `ueshm ready` once. The loads are before the store, so a cold load sits in the tool's ready wait.
8. If a game world exists and the HUD is not installed yet, calls `ClientSetHUD` on the first player controller. A null controller logs `ueshm hud waiting` once and is tried again on the next tick. The tick does not spin. Success logs `ueshm hud`.
9. When the process can render, shows the mouse cursor once a game world has a player controller, a local player, and a viewport widget. The viewport is set to `NoCapture` and `DoNotLock`, and `SetInputMode` with game-and-UI releases a capture taken when the window activated. `SetInputMode` leaves `CaptureDuringMouseDown`, so the capture mode is set again after it. A focused game viewport otherwise reports no cursor, because `bShowMouseCursor` is clear and the default capture mode is permanent. A missing widget is tried again on the next tick. The tick does not spin. Headless does not change the cursor. Look and move stay ignored, so the pointer does not turn the pawn.
10. If no game world is available, returns without popping.
11. If sync is set, returns without popping.
12. Otherwise pops up to 64 commands. A failed pop ends the drain. A failed decode ends the drain. `DispatchCommand` returning false ends the drain. `QUIT` is the command that returns false, and it does so only after its `ACK` is pushed.

There is no blocking primitive. The callback always returns true, so the ticker stays registered until shutdown.

## Handlers

All of these run on the game thread, inside the drain. Replies are pushed before the handler returns, except where a handler refuses the record and falls through.

`PING` copies the 8-byte nonce into `PONG`.

`CONSOLE` copies at most 1024 payload bytes, writes a NUL, and calls `GEngine->Exec` on the game world. `ACK` carries `u32` 1 or 0.

`SPAWN` reads `u32 count` and `f32 spacing`. The count is capped with `(ue_bulk_bytes - 4) / 12`. Previous actors are destroyed, so a window does not keep drawing a row that `STEP` no longer moves. Each new actor is an `AStaticMeshActor` spawned at the origin with `AlwaysSpawn`, set movable, then moved to `(i * spacing, 0, 0)`. `ACK` carries how many were spawned. When `FApp::CanEverRender()` is true, the mesh is `/Engine/BasicShapes/Cube`, set after the component is made movable and before the location. Headless spawn does not call `LoadObject`. The cube is loaded once, before `state` becomes 1. A missing shape logs `ueshm mesh missing <path>`. When the mesh is set, the component's material is one shared dynamic instance of `/Engine/EngineMaterials/EmissiveMeshMaterial`, an unlit engine material, with its `Color` parameter at 0.9 gray. Entry has no light and no sky, so a lit mesh in frame is black on black. A missing material logs `ueshm unlit missing` and the mesh keeps its own. Actor 0's cube is centered on the origin and fills the default eye point, so a windowed spawn then moves the pawn once to (-400, -600, 250) and aims it at (200, 0, 0). It also sets the controller to ignore look and move input. The tick shows the cursor while the window is focused. The default pawn turns with the mouse, and that pointer would otherwise turn the view off the row. Steps do not move the pawn. The position still exists under `-nullrhi`. `--window` is the launch that can render; the flag is `docs/tool.md`.

`DUMP` computes `4 + count * 12`. When that fits in the engine half, it writes `u32 count` and then `count` triples of `f32` at `ue_bulk_off`, then pushes `DONE` with that byte count. When it does not fit, the handler falls through to `ERR` and does not write the blob. The handler does not store into the tool half.

`QUERY` collects the snapshot actors that are still valid, sorts their ids, and computes `4 + count * 64`. When that fits in the engine half, it writes the count and one Entity per actor at `ue_bulk_off`, with the location and rotation read from the actor and the other fields from the record that last posed it, then pushes `DONE`. Otherwise it falls through to `ERR`. The layout is `docs/protocol.md`.

On each popped command the ticker stores `last_cmd_type` and the low 32 bits of the id. Each reply stores `last_rsp_type` and the low 32 bits of the id before the reply ring is published. That mirror is not the fence.

`QUIT` pushes `ACK` with an empty payload, calls `FPlatformMisc::RequestExit(false)`, and returns false.

`STEP` is not handled in this drain. A free-running `STEP` falls through to `ERR`.

Any other shape pushes `ERR` with the request type and returns true, so the drain continues.

A reply that does not fit in the reply ring logs `ueshm reply push failed`. The handler still returns true, except for `QUIT`, which returns false after the push attempt.

## Sync clock

`UShmTimeStep` is a `UEngineCustomTimeStep` in this module. `Engine` is already a dependency. `TimeManagement` is not. The bytes are `docs/protocol.md`.

The ticker installs it on the first callback that sees a matching `magic` and version with sync set. `UpdateTimeStep` runs on the game thread, from `UEngine::UpdateTimeAndHandleMaxTickRate`, before the world tick. Until `state` is `ue_ready` it returns true and leaves the engine clock in place, so map load still advances. After that it is the only consumer of the command ring, and it returns false so the engine keeps the delta written here.

It drains up to 64 commands. Commands before a `STEP` are applied. The `STEP` is consumed. Anything after it stays for the next loop. On that `STEP` the drain runs `CheckTable` on the tool half and remembers whether the table is live. A bad table is `ERR` from this drain, like a bad `dt`. An accepted `dt` sets `FApp`'s delta to that `dt`, advances current time by the same amount, unpauses the world, and remembers that an ack is owed. `dt <= 0` or `dt > 1` pushes `ERR` from this drain. The world is not stepped for that record.

A loop with no `STEP` sleeps in 2 ms slices for up to one 30 Hz period and rechecks the ring between slices. A `STEP` or `QUIT` that arrives during the sleep ends it. The wait does not block on the tool. The tool blocks on the reply. Reversing that deadlocks, because `STEP_ACK` is produced by the frame the wait would be holding. After the sleep, with still no accepted `STEP`, the delta is 0 and the world is paused for that tick. Pause goes through the player controller, not through `t.IdleWhenNotForeground`. A zero delta plus pause presents the frame and does not move the spawned actors.

`QUIT` pushes `ACK`, requests exit, and returns false without that idle pause.

`OnEndFrame` runs only for a `STEP` consumed this loop. It reads the `f32` at the start of the tool half. With no live table it moves each spawned actor on X by `speed * dt` with `SetActorLocation`. With a live table it reconciles the snapshot instead, as below. Then it adds `dt` to the module's sim time, release-stores `frame`, and pushes `STEP_ACK` with that sim time. A speed of 0 leaves the actors in place. Idle loops and free-running mode do not move them.

The reconcile reads the prefix and the records. It keeps its own map from id to actor, separate from the `SPAWN` row. A missing id is spawned at the origin with `AlwaysSpawn` and set movable. An id not in this table is destroyed. Each listed actor gets `SetActorLocationAndRotation` with the record's position and `FRotator(pitch, yaw, roll)`. The engine does not integrate `velocity`. When the process can render, the mesh is the record's shape from `/Engine/BasicShapes/{Cube,Sphere,Cylinder,Cone}`, changed only when the shape changes, and the material is a per-actor dynamic instance of the unlit material with `Color` set from `rgba`, updated only when `rgba` changes. Headless actors get no mesh and no `LoadObject`. When `camera_valid` is set, the pawn is moved to `camera_position` and aimed at `camera_target` with the same input-ignoring placement `SPAWN` uses. All of this happens before `frame` is stored and the ack is pushed. `frame` is the completed-step count. It is not stored from `UpdateTimeStep`. The completed dt is what the HUD calls sim rate. A rejected `STEP` does not update it.

## HUD

`AShmHud` is an `AHUD` in this module. No UMG module and no widget asset. `UEShmBridge.Build.cs` gains no dependency. `DrawHUD` runs on the game thread from `AHUD::PostRender`, which skips the call when the process cannot render. `-nullrhi` therefore draws nothing.

The lines use `UCanvas` and `GEngine->GetSmallFont()`. In order: `state`, both heartbeats, `flags`, `frame`, `last_cmd_type`, `last_cmd_id`, `last_rsp_type`, `last_rsp_id`, the last completed `STEP` dt (`step_dt`), `render`, `sim`, `sim_time`, then up to eight transcript lines. `sim_time` is the value the last `STEP_ACK` carried, in seconds, with three decimals. `frame` on screen is the last completed step. `DrawHUD` reads those fields. It does not pop a ring.

The transcript lives in the module. A popped ring record is gone. Each line is the command name, the id, and one of `ok`, `spawned`, `frame`, `err`. `PING`, a console `ACK` of 1, `DUMP`, `QUERY`, and `QUIT` are `ok`. A console `ACK` of 0 is `err`. `SPAWN` is `spawned`. A completed `STEP` is `frame`, recorded from the end-of-frame callback after the actors move. A rejected `STEP` is `err`, recorded from the drain. The header mirror is the shared-memory state. The transcript is local context under it.

`render` is the average of `1 / interval` over the last 32 wall-clock intervals between ticker callbacks. Each loop presents once, so that is the present rate in both clock modes. It is not `FApp::GetDeltaTime()`: under the sync clock that delta is 0 on idle loops and the step `dt` otherwise, and averaging it would make `render` equal `sim`. `sim` is `1 / dt` of the last completed `STEP`, or 0 if none has completed. The labels are different numbers.

## What the window shows

Earlier display captures of a macOS `step --window` run showed the HUD over a black world and no cube. A movable directional light spawned on the windowed path did not change that, so it is not in the tree. `HighResShot` cannot be sent as `CONSOLE`: `GEngine->Exec` does not reach the viewport client.

Two causes, both found on macOS with UE 5.8:

- The view. Entry gives the controller a `DefaultPawn`, and `FrameWindow` did place it at (-400, -600, 250). The camera manager then reported pitch 270.1 (straight down) and a yaw that drifted from 79 to 6 to 177 in a few seconds, because mouse look turned the pawn. With look and move input ignored, the camera held at pitch -16.4, yaw 45, which is aimed at (200, 0, 0).
- The light. With the view held, an engine-side capture of the frame was still black. With the unlit material, the 1000-cube row drew as one white bar, because neighboring cubes touch at a spacing of 100.

The capture: a throwaway program that sent one `SPAWN` of count 1, then stepped at dt 1/30 with speed 0. A screen capture of the 1024 by 768 window showed the HUD past frame 1500 and one light-gray cube, flat-shaded, just right of center on black. An engine `FScreenshotRequest` from a temporary build of the same frame showed the same cube. Neither the throwaway program nor the request is in the tree.

The other shapes went in after that capture. A second throwaway program published a table of four entities, one per shape, at x = 0, 200, 400, 600 cm with red, green, blue, and yellow `rgba` and a table camera at (-600, -600, 300) aimed at the origin. A screen capture of that window showed a red cube in front, then a green sphere, a blue cylinder, and a yellow cone, flat-colored on black, with the HUD frame line counting.
