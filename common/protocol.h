#pragma once

#include "ring.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <new>

// ASCII "UESH". The plugin treats any other value as an unpublished header.
constexpr std::uint32_t kMagic = 0x48534555;
// Layout id. A plugin built against another value never stores ue_ready.
constexpr std::uint32_t kVersion = 2;
// flags bit 0, and only that bit. Free-running sessions leave it clear.
constexpr std::uint32_t kFlagSync = 1u;
// Both sides map the header as this many bytes. The command ring starts on the next byte.
constexpr std::uint32_t kHeaderBytes = 128;
// Create size. Must cover the header, both rings, and an engine half that holds a dump of 1000 positions.
constexpr std::uint32_t kDefaultBytes = 16u * 1024u * 1024u;
// Largest payload a ring record may carry. Larger results belong in the bulk area.
constexpr std::uint32_t kMaxPayload = 1024;

// Header is published and no game world exists yet. The tool must not send.
constexpr std::uint32_t kStateCreated = 0;
// A Game or PIE world exists. The tool may send.
constexpr std::uint32_t kStateUeReady = 1;
// The tool is dropping the mapping. The plugin must stop using it.
constexpr std::uint32_t kStateClosing = 2;

// Request type. Payload is exactly one u64 nonce; any other size falls through to ERR.
constexpr std::uint16_t kPing = 1;
// Request type. Payload is raw UTF-8 with no trailing NUL, at most kMaxPayload bytes.
constexpr std::uint16_t kConsole = 2;
// Request type. Payload is exactly one u32 count and one f32 spacing.
constexpr std::uint16_t kSpawn = 3;
// Request type. Payload is empty. A non-empty payload falls through to ERR.
constexpr std::uint16_t kDump = 4;
// Request type. Payload is empty. After its ACK the handler stops the drain.
constexpr std::uint16_t kQuit = 5;
// Request type. Payload is one f32 dt in seconds. Dispatched only when sync is set.
// A free-running drain falls through to ERR. dt <= 0 or dt > 1 is ERR and does not tick.
constexpr std::uint16_t kStep = 6;
// Request type. Payload is empty. The engine writes u32 count and the snapshot's Entity records
// at ue_bulk_off, then DONE. A non-empty payload or a snapshot that does not fit is ERR.
constexpr std::uint16_t kQuery = 7;
// Reply type, above the request range. Payload is the nonce from the PING it answers.
constexpr std::uint16_t kPong = 101;
// Reply type, above the request range. Payload is one u32, except QUIT, which sends none.
constexpr std::uint16_t kAck = 102;
// Reply type, above the request range. Payload is the bulk byte count. Read bulk only after this.
constexpr std::uint16_t kDone = 103;
// Reply type, above the request range. Payload is the request type that failed, under the same id.
constexpr std::uint16_t kErr = 104;
// Reply type, above kErr. Payload is u32 frame, f32 speed, then f64 sim_time.
// Pushed from the end-of-frame callback after that step's actors have moved.
constexpr std::uint16_t kStepAck = 105;

// First byte of the command ring. Equal to the header size, so the two do not overlap.
constexpr std::uint32_t kCmdOff = kHeaderBytes;
// First byte of the reply ring. One full ring after the command ring.
constexpr std::uint32_t kRspOff = kHeaderBytes + Ring::kBytes;
// First bulk byte. One full ring after the reply ring. A shorter mapping is rejected.
constexpr std::uint32_t kBulkOff = kRspOff + Ring::kBytes;

struct Header {
	std::atomic<std::uint32_t> magic;
	std::uint32_t version;
	std::uint32_t total_size;
	std::atomic<std::uint32_t> state;
	std::atomic<std::uint32_t> tool_heartbeat;
	std::atomic<std::uint32_t> ue_heartbeat;
	std::uint32_t cmd_off;
	std::uint32_t cmd_bytes;
	std::uint32_t rsp_off;
	std::uint32_t rsp_bytes;
	std::uint32_t bulk_off;
	std::uint32_t bulk_bytes;
	std::uint32_t flags;
	std::atomic<std::uint32_t> frame;
	std::uint32_t last_cmd_type;
	std::uint32_t last_cmd_id;
	std::uint32_t last_rsp_type;
	std::uint32_t last_rsp_id;
	std::uint32_t tool_bulk_off;
	std::uint32_t tool_bulk_bytes;
	std::uint32_t ue_bulk_off;
	std::uint32_t ue_bulk_bytes;
	unsigned char pad[40];
};

static_assert(sizeof(Header) == kHeaderBytes, "header pad");
static_assert(offsetof(Header, magic) == 0, "magic");
static_assert(offsetof(Header, version) == 4, "version");
static_assert(offsetof(Header, total_size) == 8, "total_size");
static_assert(offsetof(Header, state) == 12, "state");
static_assert(offsetof(Header, tool_heartbeat) == 16, "tool_heartbeat");
static_assert(offsetof(Header, ue_heartbeat) == 20, "ue_heartbeat");
static_assert(offsetof(Header, cmd_off) == 24, "cmd_off");
static_assert(offsetof(Header, cmd_bytes) == 28, "cmd_bytes");
static_assert(offsetof(Header, rsp_off) == 32, "rsp_off");
static_assert(offsetof(Header, rsp_bytes) == 36, "rsp_bytes");
static_assert(offsetof(Header, bulk_off) == 40, "bulk_off");
static_assert(offsetof(Header, bulk_bytes) == 44, "bulk_bytes");
static_assert(offsetof(Header, flags) == 48, "flags");
static_assert(offsetof(Header, frame) == 52, "frame");
static_assert(offsetof(Header, last_cmd_type) == 56, "last_cmd_type");
static_assert(offsetof(Header, last_cmd_id) == 60, "last_cmd_id");
static_assert(offsetof(Header, last_rsp_type) == 64, "last_rsp_type");
static_assert(offsetof(Header, last_rsp_id) == 68, "last_rsp_id");
static_assert(offsetof(Header, tool_bulk_off) == 72, "tool_bulk_off");
static_assert(offsetof(Header, tool_bulk_bytes) == 76, "tool_bulk_bytes");
static_assert(offsetof(Header, ue_bulk_off) == 80, "ue_bulk_off");
static_assert(offsetof(Header, ue_bulk_bytes) == 84, "ue_bulk_bytes");
static_assert(offsetof(Header, pad) == 88, "pad");
static_assert(kCmdOff == 128, "cmd_off");
static_assert(kRspOff == 65920, "rsp_off");
static_assert(kBulkOff == 131712, "bulk_off");
static_assert(kFlagSync == 1u, "sync bit");
static_assert(kStep > kQuit && kStep < kPong, "step between request and reply");
static_assert(kStepAck > kErr, "step ack in the reply range");
static_assert(kQuery > kStep && kQuery < kPong, "query in the request range");

// ASCII "UENT" at kTableOff. Any other value, 0 included, leaves a STEP on the speed path.
constexpr std::uint32_t kTableMagic = 0x544E4555;
// Tool-half offset of the table prefix. Bytes 0..3 stay the legacy f32 speed, so the two never share a byte.
constexpr std::uint32_t kTableOff = 64;
// Largest table one STEP may carry. Bounds the engine's spawn work per step and keeps a QUERY
// far inside the engine half. A larger count is ERR and does not tick.
constexpr std::uint32_t kMaxEntities = 4096;

// Entity shapes. Each names one /Engine/BasicShapes mesh. A value of kShapeCount or more is ERR.
constexpr std::uint32_t kShapeCube = 0;
constexpr std::uint32_t kShapeSphere = 1;
constexpr std::uint32_t kShapeCylinder = 2;
constexpr std::uint32_t kShapeCone = 3;
constexpr std::uint32_t kShapeCount = 4;

// At tool_bulk_off + kTableOff. The Entity records follow it directly.
struct TablePrefix {
	std::uint32_t magic;
	std::uint32_t count;
	float camera_position[3];
	float camera_target[3];
	std::uint32_t camera_valid;
	unsigned char pad[28];
};

// One pose the tool owns. Centimeters, degrees (pitch, yaw, roll), centimeters per second.
// rgba is 0xRRGGBBAA in sRGB. The engine applies position and rotation; it does not integrate velocity.
struct Entity {
	std::uint32_t id;
	std::uint32_t shape;
	float position[3];
	float rotation[3];
	float velocity[3];
	std::uint32_t rgba;
	unsigned char pad[16];
};

static_assert(sizeof(TablePrefix) == 64, "table prefix");
static_assert(offsetof(TablePrefix, count) == 4, "table count");
static_assert(offsetof(TablePrefix, camera_position) == 8, "camera position");
static_assert(offsetof(TablePrefix, camera_target) == 20, "camera target");
static_assert(offsetof(TablePrefix, camera_valid) == 32, "camera valid");
static_assert(offsetof(TablePrefix, pad) == 36, "table pad");
static_assert(sizeof(Entity) == 64, "entity");
static_assert(offsetof(Entity, shape) == 4, "entity shape");
static_assert(offsetof(Entity, position) == 8, "entity position");
static_assert(offsetof(Entity, rotation) == 20, "entity rotation");
static_assert(offsetof(Entity, velocity) == 32, "entity velocity");
static_assert(offsetof(Entity, rgba) == 44, "entity rgba");
static_assert(offsetof(Entity, pad) == 48, "entity pad");
static_assert(kTableOff >= sizeof(float), "table clear of the speed");

// Tool-half bytes a table of `count` records spans, from the start of the half.
inline std::uint64_t TableBytes(std::uint32_t count) {
	return kTableOff + sizeof(TablePrefix) + static_cast<std::uint64_t>(count) * sizeof(Entity);
}

// Engine-half bytes a QUERY of `count` records writes: u32 count, then the records.
inline std::uint64_t QueryBytes(std::uint32_t count) {
	return sizeof(std::uint32_t) + static_cast<std::uint64_t>(count) * sizeof(Entity);
}

enum class TableState { Speed, Live, Bad };

// Speed unless the magic is kTableMagic. Bad when the count passes kMaxEntities or the half,
// or a record names an unknown shape. `tool_half` is tool_bulk_off; `bytes` is tool_bulk_bytes.
inline TableState CheckTable(const unsigned char* tool_half, std::uint32_t bytes) {
	if (tool_half == nullptr || bytes < kTableOff + sizeof(TablePrefix)) {
		return TableState::Speed;
	}
	TablePrefix prefix;
	std::memcpy(&prefix, tool_half + kTableOff, sizeof(prefix));
	if (prefix.magic != kTableMagic) {
		return TableState::Speed;
	}
	if (prefix.count > kMaxEntities || TableBytes(prefix.count) > bytes) {
		return TableState::Bad;
	}
	const unsigned char* cursor = tool_half + kTableOff + sizeof(TablePrefix);
	for (std::uint32_t i = 0; i < prefix.count; ++i) {
		Entity entity;
		std::memcpy(&entity, cursor + static_cast<std::size_t>(i) * sizeof(Entity), sizeof(entity));
		if (entity.shape >= kShapeCount) {
			return TableState::Bad;
		}
	}
	return TableState::Live;
}

struct Prefix {
	std::uint32_t size;
	std::uint16_t type;
	std::uint16_t pad;
	std::uint64_t id;
};

static_assert(sizeof(Prefix) == 16, "prefix");
static_assert(offsetof(Prefix, type) == 4, "type");
static_assert(offsetof(Prefix, pad) == 6, "pad");
static_assert(offsetof(Prefix, id) == 8, "id");

struct PingPayload {
	std::uint64_t nonce;
};
struct AckPayload {
	std::uint32_t value;
};
struct DonePayload {
	std::uint32_t bytes;
};
struct ErrPayload {
	std::uint32_t type;
};
struct SpawnPayload {
	std::uint32_t count;
	float spacing;
};
struct StepPayload {
	float dt;
};
// sim_time is the sum of every accepted dt, this step included. It sits on an 8-byte boundary.
struct StepAckPayload {
	std::uint32_t frame;
	float speed;
	double sim_time;
};

static_assert(sizeof(PingPayload) == 8, "ping");
static_assert(sizeof(AckPayload) == 4, "ack");
static_assert(sizeof(DonePayload) == 4, "done");
static_assert(sizeof(ErrPayload) == 4, "err");
static_assert(sizeof(SpawnPayload) == 8, "spawn");
static_assert(offsetof(SpawnPayload, spacing) == 4, "spacing");
static_assert(sizeof(StepPayload) == 4, "step");
static_assert(sizeof(StepAckPayload) == 16, "step ack");
static_assert(offsetof(StepAckPayload, speed) == 4, "step speed");
static_assert(offsetof(StepAckPayload, sim_time) == 8, "step sim_time");

// True when the world may tick this dt. Non-positive or above one second is ERR.
inline bool StepDtAccepted(float dt) {
	return dt > 0.f && dt <= 1.f;
}

struct Message {
	std::uint16_t type = 0;
	std::uint64_t id = 0;
	std::uint32_t size = 0;
	unsigned char payload[kMaxPayload]{};
};

// Zero the mapping, fill the header, both rings, and the bulk halves, then release-store magic.
// `flags` is stored before that release. Bit 0 set makes the plugin take the sync clock.
// False for a null base or a mapping shorter than kBulkOff. magic is not stored then.
inline bool InitRegion(void* base, std::uint32_t total_size, std::uint32_t flags = 0) {
	if (base == nullptr || total_size < kBulkOff) {
		return false;
	}
	auto* bytes = static_cast<unsigned char*>(base);
	std::memset(bytes, 0, total_size);

	auto* header = reinterpret_cast<Header*>(bytes);
	new (&header->magic) std::atomic<std::uint32_t>(0);
	new (&header->state) std::atomic<std::uint32_t>(kStateCreated);
	new (&header->tool_heartbeat) std::atomic<std::uint32_t>(0);
	new (&header->ue_heartbeat) std::atomic<std::uint32_t>(0);
	new (&header->frame) std::atomic<std::uint32_t>(0);
	header->version = kVersion;
	header->total_size = total_size;
	header->cmd_off = kCmdOff;
	header->cmd_bytes = Ring::kCapacity;
	header->rsp_off = kRspOff;
	header->rsp_bytes = Ring::kCapacity;
	header->bulk_off = kBulkOff;
	header->bulk_bytes = total_size - kBulkOff;
	header->flags = flags;
	// Low half, multiple of 8. The engine half is whatever remains, so the spans do not share a byte.
	header->tool_bulk_off = header->bulk_off;
	header->tool_bulk_bytes = (header->bulk_bytes / 2u) & ~7u;
	header->ue_bulk_off = header->tool_bulk_off + header->tool_bulk_bytes;
	header->ue_bulk_bytes = header->bulk_bytes - header->tool_bulk_bytes;
	Ring::Init(bytes + kCmdOff);
	Ring::Init(bytes + kRspOff);
	header->magic.store(kMagic, std::memory_order_release);
	return true;
}

// Write one ring record and its trailing pad. Returns the padded length, or 0 if it does not fit.
inline std::uint32_t Encode(const Message& msg, unsigned char* dest, std::uint32_t cap) {
	if (dest == nullptr || msg.size > kMaxPayload) {
		return 0;
	}
	const std::uint32_t size = 16u + msg.size;
	const std::uint32_t occ = Ring::Align8(size);
	if (occ > cap) {
		return 0;
	}
	std::memset(dest, 0, occ);
	Prefix prefix;
	prefix.size = size;
	prefix.type = msg.type;
	prefix.pad = 0;
	prefix.id = msg.id;
	std::memcpy(dest, &prefix, sizeof(prefix));
	if (msg.size != 0) {
		std::memcpy(dest + sizeof(prefix), msg.payload, msg.size);
	}
	return occ;
}

// Fill `out` from a popped record. False when the prefix disagrees with `record_size`.
inline bool Decode(const unsigned char* record, std::uint32_t record_size, Message* out) {
	if (record == nullptr || out == nullptr || record_size < sizeof(Prefix)) {
		return false;
	}
	Prefix prefix;
	std::memcpy(&prefix, record, sizeof(prefix));
	if (prefix.pad != 0 || prefix.size < sizeof(Prefix) || prefix.size > record_size) {
		return false;
	}
	const std::uint32_t payload = prefix.size - static_cast<std::uint32_t>(sizeof(Prefix));
	if (payload > kMaxPayload) {
		return false;
	}
	out->type = prefix.type;
	out->id = prefix.id;
	out->size = payload;
	if (payload != 0) {
		std::memcpy(out->payload, record + sizeof(Prefix), payload);
	}
	return true;
}
