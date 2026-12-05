# Protocol

This file owns the shared-memory layout: header, rings, records, orders, bulk, and fences. Other docs point here instead of restating it.

The binary speaks version 2. Bulk is split into a tool half and an engine half. `STEP` is dispatched only when sync is set. The tool half carries either the legacy speed or an entity table, and `QUERY` reads the engine's snapshot of that table back.

Both sides compile the same `common/protocol.h` and `common/ring.h`. Shared structs use fixed-width integers, explicit alignment, and little-endian stores. They contain no pointers, no STL, and no exceptions. `static_assert` pins `sizeof` and `offsetof` on both builds.

## Names

The logical name is `ueshm-` plus 8 lowercase hex digits. `uectl` draws those digits from `std::random_device`. The plugin receives the logical name as `-ShmName=`.

| Host | Object name |
|---|---|
| macOS, Linux | `/` plus the logical name |
| Windows | `Local\` plus the logical name |

macOS rejects a POSIX shared-memory name longer than 31 bytes, including the leading slash. `/ueshm-` plus 8 hex fits. A longer name fails `ShmRegion::Create`.

`ShmRegion::Create` is the tool. On POSIX it `shm_unlink`s a stale object of that name, then `shm_open`s with `O_CREAT|O_EXCL`, `ftruncate`s once, and `mmap`s. The destructor unmaps, closes, and unlinks. On Windows it `CreateFileMappingA`s a pagefile mapping. `SetLastError(0)` runs first so `ERROR_ALREADY_EXISTS` means this call found an existing name. The mapping disappears with the last handle, so the tool keeps its handle until the child has exited. `Open` reads the size with `NtQuerySection` (`SectionBasicInformation`) and falls back to `VirtualQuery`. `shm_win.cpp` is Win64 only.

`Create` returns an empty region for an empty name or a zero size. The mapping is zero-filled by the OS. `InitRegion` also `memset`s the whole mapping before it publishes the header.

## Header

128 bytes. `InitRegion` writes every field, inits both rings, then release-stores `magic`. The plugin acquire-loads `magic` and only then trusts the rest. A null base, or a mapping shorter than `kBulkOff` (131712), is rejected and `magic` stays 0.

| Offset | Field | Type | Writer | Meaning |
|---|---|---|---|---|
| 0 | `magic` | atomic `u32` | tool, last | `0x48534555` (`UESH`) once the header is published |
| 4 | `version` | `u32` | tool | `2` |
| 8 | `total_size` | `u32` | tool | mapped bytes |
| 12 | `state` | atomic `u32` | both | `0` created, `1` ue_ready, `2` closing |
| 16 | `tool_heartbeat` | atomic `u32` | tool | incremented by 1 on every poll |
| 20 | `ue_heartbeat` | atomic `u32` | plugin | incremented by 1 on every tick |
| 24 | `cmd_off` | `u32` | tool | 128. First byte of the command ring (`head`) |
| 28 | `cmd_bytes` | `u32` | tool | 65536. Data capacity, not the mapped ring span |
| 32 | `rsp_off` | `u32` | tool | 65920. First byte of the reply ring |
| 36 | `rsp_bytes` | `u32` | tool | 65536 |
| 40 | `bulk_off` | `u32` | tool | 131712. First byte of the whole bulk span |
| 44 | `bulk_bytes` | `u32` | tool | `total_size - bulk_off`. 16645504 in the default 16 MiB region |
| 48 | `flags` | `u32` | tool, before `magic` | bit 0 is sync. `uectl step` sets it. The other commands set it only with `--sync` |
| 52 | `frame` | atomic `u32` | plugin | completed steps. Stays 0 until an accepted `STEP` finishes. Release-stored on that end-of-frame callback |
| 56 | `last_cmd_type` | `u32` | plugin, when a command is popped | wire type |
| 60 | `last_cmd_id` | `u32` | plugin | low 32 bits of the ring id |
| 64 | `last_rsp_type` | `u32` | plugin, before the reply is pushed | wire type |
| 68 | `last_rsp_id` | `u32` | plugin | low 32 bits of the ring id |
| 72 | `tool_bulk_off` | `u32` | tool | 131712. Same as `bulk_off` |
| 76 | `tool_bulk_bytes` | `u32` | tool | `bulk_bytes / 2`, rounded down to a multiple of 8. 8322752 by default |
| 80 | `ue_bulk_off` | `u32` | tool | 8454464 by default |
| 84 | `ue_bulk_bytes` | `u32` | tool | the rest of the span. 8322752 by default |
| 88 | `pad` | 40 bytes | tool | zero |

`state` moves `0 → 1` when the plugin first sees a `UWorld` of type Game or PIE, with a release store. The tool acquire-loads it. The tool stores `2` in its session destructor, including after a timeout or a crash. Heartbeats use relaxed adds. They are liveness counters, not fences.

A version other than `kVersion` never stores `state = 1`. The tool then hits the ready timeout.

Default region, widths not to scale:

```
0        128      65920    131712                         16777216
| header | cmd ring | rsp ring | bulk                                  |
```

Each ring's mapped span is 65792 bytes: 128 for `head`, 128 for `tail`, 65536 of data. `cmd_off` and `rsp_off` point at that ring's `head`.

## Rings

One producer, one consumer, in bytes. The command ring's producer is the tool and its consumer is the plugin. The reply ring is the opposite. Two consumers on one ring is a broken session.

`head` is the producer byte offset. `tail` is the consumer byte offset. Both are monotonic `uint32_t`. Bytes in use are `head - tail`, computed unsigned. The data index is `counter & 65535`. Empty means `head == tail`.

A record is never split across the end of the data. If the bytes left at the end are shorter than the record, that tail is skipped and the record is written at offset 0. The producer writes a `u32` 0 into a skipped tail when the gap is at least 4 bytes, so a consumer that looks there does not treat leftover bytes as a size. Full means the next record, including a skipped tail, would push `head - tail` past 65536.

`Push` rejects a null record, a length below 16, a length above 65536, a length that is not a multiple of 8, or a length that disagrees with `Align8` of the record's first `u32`. The producer copies the bytes, then release-stores `head`. The consumer acquire-loads `head`, copies, then release-stores `tail`.

`std::atomic<uint32_t>` is required to be lock-free and 4 bytes wide. That is static-asserted.

## Records

Each ring entry is a 16-byte prefix, the payload, then zeros out to a multiple of 8.

```
u32 size | u16 type | u16 pad | u64 id | payload | pad to 8
```

`pad` is 0 so that `id` is 8-byte aligned. `size` is 16 plus the payload length. It does not include the trailing pad. The ring advances by `Align8(size)`.

`id` is a tool counter starting at 1. Replies copy it. `uectl` discards a reply whose `id` is not the one it is waiting on, and keeps polling until the match or the reply timeout.

`Encode` returns 0 if the payload is larger than 1024 or the destination cannot hold the padded record. `Decode` rejects a short buffer, a non-zero `pad`, a `size` below 16, a `size` past the popped record, or a payload above 1024.

Local `Message` objects are not stored in the region. Only the encoded bytes are.

## Orders

| Type | Value | Payload | Reply |
|---|---|---|---|
| `PING` | 1 | `u64` nonce | `PONG` (101) plus the same nonce |
| `CONSOLE` | 2 | raw UTF-8, no NUL | `ACK` (102) plus `u32 ok` |
| `SPAWN` | 3 | `u32 count`, `f32 spacing` | `ACK` plus `u32 spawned` |
| `DUMP` | 4 | empty | `DONE` (103) plus `u32 bytes` |
| `QUIT` | 5 | empty | `ACK` with no payload |
| `STEP` | 6 | `f32 dt` seconds | `STEP_ACK` (105) plus `u32 frame`, `f32 speed`, `f64 sim_time`, or `ERR` |
| `QUERY` | 7 | empty | `DONE` plus `u32 bytes` |

Anything else, including a known type with the wrong payload size, is `ERR` (104). The payload is a `u32` holding the request's type. The id is the request's id.

`CONSOLE` is handed to `GEngine->Exec` on the game world. The handler adds a NUL. `ok` is 1 when `Exec` returns true, and 0 when the engine, the world, or `Exec` refuses it. `demo` sends the bytes `stat fps`.

`SPAWN` replaces any actors a previous `SPAWN` created. Actor `i` is a movable `AStaticMeshActor` at world position `(i * spacing, 0, 0)`, in centimeters. The actor is spawned at the origin, the mesh component is set movable, then the location is applied. A static component would ignore the location. Collision handling is `AlwaysSpawn`. The count is capped to what the engine half can hold: `(ue_bulk_bytes - 4) / 12`. The ack's `spawned` value is how many actors exist after the call, which can be less than `count` if a spawn returns null. The mesh, if any, is `docs/plugin.md`.

`DUMP` writes `u32 count`, then `count × 3 × f32` positions, in spawn order, at `ue_bulk_off`. It writes the blob first, then pushes `DONE`. `DONE.bytes` equals `4 + count * 12`. A blob that does not fit in `ue_bulk_bytes` gets `ERR` and does not write. The tool checks `|x - i * spacing| <= 0.01` and `y == z == 0` only after the matching `DONE`. `demo` does not write the tool half.

`QUIT` pushes `ACK`, then calls `FPlatformMisc::RequestExit(false)`. The handler returns after that, and the drain stops for the rest of that batch.

`STEP` is dispatched only when sync is set. A free-running drain pushes `ERR` and does not tick. Request types 6 and 7 stay above the other request values and below the reply range. Reply type 105 stays above `ERR`. The payload is one `f32` `dt` in seconds. `dt <= 0` or `dt > 1` is `ERR`, and the world does not tick for that record. A live table that fails the checks in Tool half is also `ERR` and does not tick. The drain checks the table when it pops `STEP`. The end-of-frame callback applies it. An accepted `STEP` is the last record consumed in that batch. Records after it stay on the ring until the next loop.

`STEP_ACK` payload is 16 bytes: `u32 frame` at 0, `f32 speed` at 4, then `f64 sim_time` at 8. `frame` is the completed-step count just release-stored in the header. `speed` is the `f32` read from the first four bytes of the tool half. `sim_time` is the sum, in seconds, of the `dt` of every accepted `STEP` this session, this one included. A rejected `STEP` adds nothing. The ack is pushed from the end-of-frame callback, after the world tick and after the actors have moved, not from the drain that popped `STEP`. Every other reply is pushed from its handler, immediately. Do not publish `frame` when `STEP` is merely popped. That would make the counter visible before the tick has moved the actors.

An accepted `STEP` sets `FApp`'s delta to `dt` and advances current time by that same `dt`. The sync clock returns before the world tick, so the engine does not replace that delta.

`QUERY` has an empty payload. The engine writes `u32 count` at `ue_bulk_off`, then `count` Entity records starting 4 bytes later, sorted by ascending `id`, then pushes `DONE` with `bytes = 4 + count * 64`. `position` and `rotation` are read back from each snapshot actor. The engine stores the rotation as a quaternion, so a yaw outside (-180, 180] comes back wrapped into it. `id`, `shape`, `velocity`, and `rgba` are the values of the record that last posed the actor. `pad` is zero. A snapshot that does not fit in `ue_bulk_bytes` gets `ERR` and does not write. With no live table yet, `count` is 0. `DUMP` stays the `SPAWN` position blob. `SPAWN` and the snapshot are separate actor sets, and neither order touches the other's actors.

## Tool half

Two layouts share the tool half. Byte 0 is always the legacy `f32 speed`. At byte 64 is the table prefix, and its Entity records follow it from byte 128.

Prefix, 64 bytes:

| Offset | Field | Type | Meaning |
|---|---|---|---|
| 0 | `magic` | `u32` | `0x544E4555` (`UENT`) for a live table. Any other value, 0 included, is the speed path |
| 4 | `count` | `u32` | Entity records that follow |
| 8 | `camera_position` | `f32[3]` | centimeters |
| 20 | `camera_target` | `f32[3]` | centimeters |
| 32 | `camera_valid` | `u32` | nonzero places the pawn at `camera_position`, aimed at `camera_target` |
| 36 | `pad` | 28 bytes | zero |

Entity, 64 bytes:

| Offset | Field | Type | Meaning |
|---|---|---|---|
| 0 | `id` | `u32` | the tool's name for this actor |
| 4 | `shape` | `u32` | 0 cube, 1 sphere, 2 cylinder, 3 cone |
| 8 | `position` | `f32[3]` | centimeters |
| 20 | `rotation` | `f32[3]` | degrees, in `FRotator` order: pitch, yaw, roll |
| 32 | `velocity` | `f32[3]` | centimeters per second. The tool integrates it. The engine does not |
| 44 | `rgba` | `u32` | `0xRRGGBBAA`, sRGB |
| 48 | `pad` | 16 bytes | zero |

A `STEP` with magic not equal to `UENT` is the speed path: the `SPAWN` actors move by `speed * dt` on X. A `STEP` with a live magic applies the table and does not integrate speed. `STEP_ACK.speed` is still the `f32` at byte 0 either way.

A live table is `ERR` for that `STEP`, with no tick, when `count` is above 4096, when `128 + count * 64` passes `tool_bulk_bytes`, or when any record's `shape` is 4 or more. The cap bounds the engine's spawn work for one step. The largest table is 262272 bytes, and its `QUERY` is 262148, both far inside the default halves.

Applying the table reconciles by `id`. An id with no actor gets one. An actor whose id is not in this table is destroyed. Every listed actor takes that record's shape, location, and rotation. Ids should be unique. A repeated id names the same actor, and its later record wins. `uectl step` never writes byte 64, so its steps stay on the speed path.

## Bulk

`bulk_off` and `bulk_bytes` name the whole span. The halves are a split of that span, not a third region. The tool is the only writer of `[tool_bulk_off, tool_bulk_off + tool_bulk_bytes)`. The engine is the only writer of the engine half. Either side may read either half. No byte has two writers. There is no lock, seqlock, or generation counter.

The tool reads the engine half only after the matching reply. The plugin finishes the `memcpy`, stores `last_rsp_*`, then release-stores the reply ring's `head`. The tool acquire-loads that `head` before it reads the engine half. The engine reads the tool half when it pops a `STEP`, to check the table, and again while applying that `STEP` on the end-of-frame callback. The tool writes the speed, the prefix, and the records before it pushes `STEP`, and does not write them again until the matching reply. The command ring's release/acquire is that fence.

`last_cmd_*` and `last_rsp_*` are a mirror. They are not a fence. The reply ring is the fence for engine-half bytes. `frame`'s release store is the fence for the completed-step count. `DUMP` and `QUERY` are what publish poses into the engine half.

## Fences

| Store | Order | What it publishes |
|---|---|---|
| `magic` | release, after the header and both rings are initialized | the header |
| `state = 1` | release | a game world exists |
| `state = 2` | release | the tool is tearing the region down |
| ring `head` | release, after the record bytes are copied | that record |
| ring `tail` | release, after the consumer has copied | the slot can be reused |
| `frame` | release, after that step's actors have moved and before `STEP_ACK` is pushed | the completed-step count |
| heartbeats | relaxed | nothing |
