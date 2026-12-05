# ueshm

`uectl` creates one shared-memory region and drives Unreal. `UEShmBridge` only opens that region. This file is standing guidance. It is not the spec.

When this file and a living doc disagree, the doc wins. Protocol numbers stay in `docs/protocol.md`. Do not copy them into this file.

## Already in every session

`.cursor/rules/docs-sync.mdc` names which doc owns which facts. Update that doc in the same change as the code. `/doc-drift` checks the pairs. `.cursor/rules/conventional-commits.mdc` is the commit message rule. `/commit` creates the commit. `/commit-message` only prints one. `/small-commits` slices a task into focused commits and creates each one with `/commit`. `/onboard` is the orientation pass, and it stops at the map.

`docs/milestones/M1.md` and `docs/keynote/` are the milestone record. Leave them as written.

## Before editing

Open the owning doc from `docs-sync.mdc`, then the sources it names.

`common/protocol.h`, `common/ring.h`, and `common/shm_*.cpp` are one source. The tool includes the headers and links `shm_*.cpp`. The plugin includes those same headers and that same `shm_*.cpp`. A layout change updates the header and `docs/protocol.md` together, and both sides ship together. There is no older reader.

Printed lines and `ueshm` log lines are part of the contract. The owning doc names them. Change the string and that doc in the same edit.

## Traps

The owning doc has the bytes, the timeouts, and the formulas. These are the refusals.

- One producer and one consumer on each ring. In sync mode the timestep is the only command consumer. The ticker still records liveness and readiness, and it does not pop.
- One writer per bulk address. No lock, seqlock, mutex, or generation counter. The fences are the table in `docs/protocol.md`.
- `UpdateTimeStep` returns every loop. It does not wait on the tool. The tool waits on the reply. Reversing that deadlocks, because the reply is produced by the frame the wait would be holding.
- Publish `frame` and `STEP_ACK` from the end-of-frame path, after that step's actors have moved. `docs/protocol.md` owns that order.
- Leave `demo` on the free-running path `docs/tool.md` describes, including the acceptance checks that file states.
- Render rate is the wall clock between ticker callbacks. Sim rate is the last completed step. `docs/plugin.md` owns both formulas.
- Do not install the sync clock from ini. `docs/plugin.md` owns how sync is selected and how `t.IdleWhenNotForeground` is pinned. That cvar is cheat.
- The HUD stays the `AHUD` already in the plugin. No UMG, no widget asset, and no new module dependency. A headless spawn does not load a mesh.
- The window shows the cubes only because the view ignores mouse input and the mesh is unlit. `docs/plugin.md` records the capture. Add a visual change only after a capture has shown it.
- Pass an absolute `.uproject` path. A relative one is resolved from `Engine/Binaries/<platform>/`.

## Code

C++17. Exceptions are off. Return false, 0, or an empty region. Indentation is tabs. Match the file you are editing.

A new `constexpr` gets a comment that states the constraint: what the value protects, and what fails if it changes. A layout constant also gets a `static_assert` on `sizeof` or `offsetof`. Shared structs stay free of pointers and STL.

Comments sit above the declaration, in one or two sentences. Name the guarantee and the failure.

## Check

From the repo root:

```
cmake -S . -B build && cmake --build build && ctest --test-dir build
```

On Windows the Visual Studio generator defaults to Win32, and `shm_win.cpp` is 64-bit. Pass `-A x64`, and pass the Release config through to the build and to `ctest`. If this differs from `docs/build.md`, that file wins. It also owns the test names, CI, and the plugin build.

CMake does not build the plugin. Build it once before any engine command, or a launch under `-unattended` will not compile the missing module. After a macOS relink, delete `project/Binaries/Mac/UnrealEditor.modules` and `UnrealEditor.target` and rebuild when the manifest still names an older dylib.

`ctest` does not start Unreal. Do not add a test that does. A change the plugin must see is checked by the manual runs in `docs/tool.md` and `docs/build.md`.
