#include "Commands.h"

#include "CoreMinimal.h"
#include "Engine/Engine.h"
#include "Engine/StaticMesh.h"
#include "Engine/StaticMeshActor.h"
#include "Engine/World.h"
#include "GameFramework/Pawn.h"
#include "GameFramework/PlayerController.h"
#include "HAL/PlatformMisc.h"
#include "HAL/PlatformTime.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Materials/MaterialInterface.h"
#include "Misc/App.h"
#include "UObject/Package.h"

namespace {

TArray<AStaticMeshActor*> Spawned;

// Game thread only. The drain, the end-of-frame callback, and DrawHUD do not run together.
struct Note {
	std::uint16_t type = 0;
	std::uint64_t id = 0;
	const char* result = nullptr;
};

Note Transcript[kTranscriptCap];
int TranscriptCount = 0;

float LastCompletedDt = 0.f;
bool bStepCompleted = false;
double SimSeconds = 0.0;

// Loop intervals kept for the render-rate average. About one second at the 30 Hz idle period, so the line follows a change.
constexpr int kRenderSamples = 32;
double RenderSamples[kRenderSamples]{};
int RenderCount = 0;
double RenderSum = 0.0;
double LastLoopSeconds = 0.0;

UStaticMesh* CachedShapes[kShapeCount]{};
bool bShapeTried[kShapeCount]{};
UMaterialInterface* CachedUnlit = nullptr;
bool bUnlitTried = false;
UMaterialInstanceDynamic* SpawnColor = nullptr;

// Engine material with an unlit shading model and a "Color" vector parameter.
// Entry has no light and no sky, so a lit mesh in frame is black on black.
UMaterialInterface* WindowUnlit() {
	if (!FApp::CanEverRender()) {
		return nullptr;
	}
	if (!bUnlitTried) {
		bUnlitTried = true;
		CachedUnlit = LoadObject<UMaterialInterface>(
			nullptr, TEXT("/Engine/EngineMaterials/EmissiveMeshMaterial.EmissiveMeshMaterial"));
		if (CachedUnlit == nullptr) {
			UE_LOG(LogTemp, Error, TEXT("ueshm unlit missing"));
		} else {
			CachedUnlit->AddToRoot();
		}
	}
	return CachedUnlit;
}

// The /Engine/BasicShapes mesh for `shape`, or null when this process cannot render, the shape is
// unknown, or the asset is missing. Headless does not call LoadObject. Each shape loads once.
UStaticMesh* ShapeMesh(std::uint32_t shape) {
	if (!FApp::CanEverRender() || shape >= kShapeCount) {
		return nullptr;
	}
	static const TCHAR* const kPaths[kShapeCount] = {
		TEXT("/Engine/BasicShapes/Cube.Cube"),
		TEXT("/Engine/BasicShapes/Sphere.Sphere"),
		TEXT("/Engine/BasicShapes/Cylinder.Cylinder"),
		TEXT("/Engine/BasicShapes/Cone.Cone"),
	};
	if (!bShapeTried[shape]) {
		bShapeTried[shape] = true;
		CachedShapes[shape] = LoadObject<UStaticMesh>(nullptr, kPaths[shape]);
		if (CachedShapes[shape] == nullptr) {
			UE_LOG(LogTemp, Error, TEXT("ueshm mesh missing %s"), kPaths[shape]);
		} else {
			CachedShapes[shape]->AddToRoot();
		}
	}
	return CachedShapes[shape];
}

// The engine cube SPAWN uses. Null under the same rules as ShapeMesh.
UStaticMesh* WindowCube() {
	return ShapeMesh(kShapeCube);
}

// Put the pawn at `where`, aimed at `at`. Look and move input stay ignored afterwards.
void PlaceView(UWorld* world, const FVector& where, const FVector& at) {
	if (world == nullptr) {
		return;
	}
	APlayerController* controller = world->GetFirstPlayerController();
	if (controller == nullptr) {
		return;
	}
	const FRotator look = (at - where).Rotation();
	// The default pawn turns with the mouse. Without these a cursor over the window spins the view off the row.
	controller->SetIgnoreLookInput(true);
	controller->SetIgnoreMoveInput(true);
	if (APawn* pawn = controller->GetPawn()) {
		pawn->SetActorLocation(where);
		pawn->SetActorRotation(look);
	}
	controller->SetControlRotation(look);
}

// Park the pawn off the row once. Actor 0's cube is centered on the origin and fills the default eye point.
void FrameWindow(UWorld* world) {
	PlaceView(world, FVector(-400.0, -600.0, 250.0), FVector(200.0, 0.0, 0.0));
}

// One snapshot actor and the record that last posed it. QUERY reads the pose from the actor.
struct TableEntry {
	AStaticMeshActor* actor = nullptr;
	UMaterialInstanceDynamic* color = nullptr;
	Entity record{};
};

// Separate from Spawned. SPAWN does not touch these, and a table does not touch the SPAWN row.
TMap<std::uint32_t, TableEntry> TableActors;

// sRGB 0xRRGGBBAA to the linear color the unlit material takes.
FLinearColor RgbaColor(std::uint32_t rgba) {
	const FColor srgb(
		static_cast<uint8>(rgba >> 24), static_cast<uint8>(rgba >> 16), static_cast<uint8>(rgba >> 8),
		static_cast<uint8>(rgba));
	return FLinearColor(srgb);
}

// Mesh and color for `entry` when the process can render. Headless leaves the component empty.
void DressEntry(TableEntry& entry, const Entity& record, bool fresh) {
	UStaticMeshComponent* mesh = entry.actor->GetStaticMeshComponent();
	if (mesh == nullptr) {
		return;
	}
	UStaticMesh* shape = ShapeMesh(record.shape);
	if (shape == nullptr) {
		return;
	}
	if (fresh || entry.record.shape != record.shape) {
		mesh->SetStaticMesh(shape);
	}
	if (entry.color == nullptr) {
		if (UMaterialInterface* unlit = WindowUnlit()) {
			entry.color = UMaterialInstanceDynamic::Create(unlit, entry.actor);
			entry.color->SetVectorParameterValue(TEXT("Color"), RgbaColor(record.rgba));
		}
	} else if (entry.record.rgba != record.rgba) {
		entry.color->SetVectorParameterValue(TEXT("Color"), RgbaColor(record.rgba));
	}
	if (entry.color != nullptr) {
		mesh->SetMaterial(0, entry.color);
	}
}

}  // namespace

// Reconcile the snapshot actors with the live table at `tool_half`, then place the pawn
// when camera_valid is set. Call only for a STEP whose CheckTable was Live.
void ApplyTable(UWorld* world, const unsigned char* tool_half) {
	if (world == nullptr || tool_half == nullptr) {
		return;
	}
	TablePrefix prefix;
	std::memcpy(&prefix, tool_half + kTableOff, sizeof(prefix));
	const unsigned char* cursor = tool_half + kTableOff + sizeof(TablePrefix);
	TSet<std::uint32_t> seen;
	seen.Reserve(static_cast<int32>(prefix.count));
	FActorSpawnParameters params;
	params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
	for (std::uint32_t i = 0; i < prefix.count; ++i) {
		Entity record;
		std::memcpy(&record, cursor + static_cast<std::size_t>(i) * sizeof(Entity), sizeof(record));
		seen.Add(record.id);
		TableEntry& entry = TableActors.FindOrAdd(record.id);
		bool fresh = false;
		if (!IsValid(entry.actor)) {
			entry = TableEntry();
			entry.actor = world->SpawnActor<AStaticMeshActor>(FVector::ZeroVector, FRotator::ZeroRotator, params);
			if (entry.actor == nullptr) {
				TableActors.Remove(record.id);
				continue;
			}
			// Movable before the pose. A static component ignores SetActorLocation.
			if (UStaticMeshComponent* mesh = entry.actor->GetStaticMeshComponent()) {
				mesh->SetMobility(EComponentMobility::Movable);
			}
			fresh = true;
		}
		DressEntry(entry, record, fresh);
		entry.actor->SetActorLocationAndRotation(
			FVector(record.position[0], record.position[1], record.position[2]),
			FRotator(record.rotation[0], record.rotation[1], record.rotation[2]));
		entry.record = record;
	}
	for (auto it = TableActors.CreateIterator(); it; ++it) {
		if (!seen.Contains(it.Key())) {
			if (IsValid(it.Value().actor)) {
				it.Value().actor->Destroy();
			}
			it.RemoveCurrent();
		}
	}
	if (prefix.camera_valid != 0) {
		PlaceView(
			world,
			FVector(prefix.camera_position[0], prefix.camera_position[1], prefix.camera_position[2]),
			FVector(prefix.camera_target[0], prefix.camera_target[1], prefix.camera_target[2]));
	}
}

// First Game or PIE world, or null. Editor worlds do not count.
UWorld* FindGameWorld() {
	if (!GEngine) {
		return nullptr;
	}
	for (const FWorldContext& context : GEngine->GetWorldContexts()) {
		UWorld* world = context.World();
		if (world && (world->WorldType == EWorldType::Game || world->WorldType == EWorldType::PIE)) {
			return world;
		}
	}
	return nullptr;
}

// Encode and push. False if the ring refuses the record.
// Stores last_rsp_* before the push when `header` is set.
bool PublishReply(Ring& replies, const Message& reply, Header* header) {
	if (header != nullptr) {
		header->last_rsp_type = reply.type;
		header->last_rsp_id = static_cast<std::uint32_t>(reply.id);
	}
	unsigned char buf[16 + kMaxPayload + 8];
	const std::uint32_t occ = Encode(reply, buf, sizeof(buf));
	if (occ == 0 || !replies.Push(buf, occ)) {
		UE_LOG(LogTemp, Error, TEXT("ueshm reply push failed"));
		return false;
	}
	return true;
}

// Copies the newest lines into `out`, oldest first. Returns how many were written.
int CopyTranscript(TranscriptLine* out, int cap) {
	if (out == nullptr || cap <= 0 || TranscriptCount <= 0) {
		return 0;
	}
	const int have = TranscriptCount < kTranscriptCap ? TranscriptCount : kTranscriptCap;
	const int n = have < cap ? have : cap;
	const int start = TranscriptCount - n;
	for (int i = 0; i < n; ++i) {
		const Note& slot = Transcript[(start + i) % kTranscriptCap];
		out[i].type = slot.type;
		out[i].id = slot.id;
		out[i].result = slot.result;
	}
	return n;
}

// Records one handled command. Keeps `kTranscriptCap`. `result` is ok, spawned, frame, or err.
void NoteCommand(std::uint16_t type, std::uint64_t id, const char* result) {
	Note& slot = Transcript[TranscriptCount % kTranscriptCap];
	slot.type = type;
	slot.id = id;
	slot.result = result != nullptr ? result : "err";
	++TranscriptCount;
}

// The dt of a STEP whose actors have already moved. Sim rate and sim time stay 0 until this runs.
void NoteCompletedStep(float dt) {
	LastCompletedDt = dt;
	bStepCompleted = true;
	SimSeconds += static_cast<double>(dt);
}

// Sum of every completed STEP's dt, in seconds. A rejected STEP adds nothing.
double SimTime() {
	return SimSeconds;
}

// Samples the wall-clock time since the previous call. The first call only sets the start.
void NoteRenderDelta() {
	// Not FApp's delta. The sync clock writes 0 on idle loops and the step dt otherwise, and neither is a present.
	const double now = FPlatformTime::Seconds();
	const double dt = LastLoopSeconds > 0.0 ? now - LastLoopSeconds : 0.0;
	LastLoopSeconds = now;
	if (!(dt > 0.0)) {
		return;
	}
	const double sample = 1.0 / dt;
	const int slot = RenderCount % kRenderSamples;
	if (RenderCount >= kRenderSamples) {
		RenderSum -= RenderSamples[slot];
	}
	RenderSamples[slot] = sample;
	RenderSum += sample;
	++RenderCount;
}

// Average of the samples NoteRenderDelta kept. 0 if none.
float RenderRate() {
	const int n = RenderCount < kRenderSamples ? RenderCount : kRenderSamples;
	if (n == 0) {
		return 0.f;
	}
	return static_cast<float>(RenderSum / static_cast<double>(n));
}

// 1/dt of the last completed STEP. 0 if none has completed.
float SimRate() {
	if (!bStepCompleted || !(LastCompletedDt > 0.f)) {
		return 0.f;
	}
	return 1.f / LastCompletedDt;
}

// dt of the last completed STEP, or 0.
float LastStepDt() {
	return bStepCompleted ? LastCompletedDt : 0.f;
}

// Loads the four shapes and the unlit material when this process can render. Headless returns without LoadObject.
void WarmWindowMesh() {
	for (std::uint32_t shape = 0; shape < kShapeCount; ++shape) {
		ShapeMesh(shape);
	}
	WindowUnlit();
}

// Move each spawned actor by `speed * dt` on X. A zero speed leaves them in place.
void IntegrateSpawned(float speed, float dt) {
	if (speed == 0.f) {
		return;
	}
	const double delta = static_cast<double>(speed) * static_cast<double>(dt);
	for (AStaticMeshActor* actor : Spawned) {
		if (actor == nullptr) {
			continue;
		}
		const FVector loc = actor->GetActorLocation();
		actor->SetActorLocation(FVector(loc.X + delta, loc.Y, loc.Z));
	}
}

namespace {

// A reply of `type` that copies the command id. The payload length stays 0.
Message Reply(const Message& command, std::uint16_t type) {
	Message out;
	out.type = type;
	out.id = command.id;
	return out;
}

}  // namespace

// False after QUIT, once its ACK is on the reply ring.
// DUMP and QUERY write at `bulk` before their reply. `bulk` is the engine half.
bool DispatchCommand(
	const Message& command,
	Ring& replies,
	UWorld* world,
	unsigned char* bulk,
	std::uint32_t bulk_bytes,
	Header* header) {
	if (command.type == kPing && command.size == sizeof(PingPayload)) {
		Message out = Reply(command, kPong);
		out.size = sizeof(PingPayload);
		std::memcpy(out.payload, command.payload, sizeof(PingPayload));
		NoteCommand(command.type, command.id, "ok");
		PublishReply(replies, out, header);
		return true;
	}

	if (command.type == kConsole) {
		char text[kMaxPayload + 1];
		const std::uint32_t n = command.size < kMaxPayload ? command.size : kMaxPayload;
		if (n != 0) {
			std::memcpy(text, command.payload, n);
		}
		text[n] = '\0';
		const bool ran = GEngine && world && GEngine->Exec(world, UTF8_TO_TCHAR(text));
		Message out = Reply(command, kAck);
		out.size = sizeof(AckPayload);
		AckPayload ack;
		ack.value = ran ? 1u : 0u;
		std::memcpy(out.payload, &ack, sizeof(ack));
		NoteCommand(command.type, command.id, ran ? "ok" : "err");
		PublishReply(replies, out, header);
		return true;
	}

	if (command.type == kSpawn && command.size == sizeof(SpawnPayload) && bulk != nullptr) {
		SpawnPayload request;
		std::memcpy(&request, command.payload, sizeof(request));
		const std::uint32_t fit = bulk_bytes >= 4 ? (bulk_bytes - 4) / 12 : 0;
		const std::uint32_t count = request.count < fit ? request.count : fit;
		// Destroyed, not only forgotten. A window would otherwise keep drawing the old row where STEP no longer moves it.
		for (AStaticMeshActor* actor : Spawned) {
			if (IsValid(actor)) {
				actor->Destroy();
			}
		}
		Spawned.Reset();
		FActorSpawnParameters params;
		params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
		UStaticMesh* cube = WindowCube();
		if (cube != nullptr && SpawnColor == nullptr) {
			if (UMaterialInterface* unlit = WindowUnlit()) {
				SpawnColor = UMaterialInstanceDynamic::Create(unlit, GetTransientPackage());
				SpawnColor->AddToRoot();
				SpawnColor->SetVectorParameterValue(TEXT("Color"), FLinearColor(0.9f, 0.9f, 0.9f, 1.f));
			}
		}
		if (world) {
			for (std::uint32_t i = 0; i < count; ++i) {
				AStaticMeshActor* actor = world->SpawnActor<AStaticMeshActor>(FVector::ZeroVector, FRotator::ZeroRotator, params);
				if (!actor) {
					break;
				}
				if (UStaticMeshComponent* mesh = actor->GetStaticMeshComponent()) {
					// Movable before the location. A static component ignores SetActorLocation.
					mesh->SetMobility(EComponentMobility::Movable);
					if (cube != nullptr) {
						mesh->SetStaticMesh(cube);
						if (SpawnColor != nullptr) {
							mesh->SetMaterial(0, SpawnColor);
						}
					}
				}
				const double x = static_cast<double>(i) * static_cast<double>(request.spacing);
				actor->SetActorLocation(FVector(x, 0.0, 0.0));
				Spawned.Add(actor);
			}
		}
		if (cube != nullptr) {
			FrameWindow(world);
		}
		Message out = Reply(command, kAck);
		out.size = sizeof(AckPayload);
		AckPayload ack;
		ack.value = static_cast<std::uint32_t>(Spawned.Num());
		std::memcpy(out.payload, &ack, sizeof(ack));
		NoteCommand(command.type, command.id, "spawned");
		PublishReply(replies, out, header);
		return true;
	}

	if (command.type == kDump && command.size == 0 && bulk != nullptr) {
		const std::uint32_t count = static_cast<std::uint32_t>(Spawned.Num());
		const std::uint32_t nbytes = 4u + count * 12u;
		if (nbytes <= bulk_bytes) {
			std::memcpy(bulk, &count, sizeof(count));
			unsigned char* cursor = bulk + sizeof(count);
			for (AStaticMeshActor* actor : Spawned) {
				const FVector loc = actor->GetActorLocation();
				const float xyz[3] = {
					static_cast<float>(loc.X),
					static_cast<float>(loc.Y),
					static_cast<float>(loc.Z),
				};
				std::memcpy(cursor, xyz, sizeof(xyz));
				cursor += sizeof(xyz);
			}
			Message out = Reply(command, kDone);
			out.size = sizeof(DonePayload);
			DonePayload done;
			done.bytes = nbytes;
			std::memcpy(out.payload, &done, sizeof(done));
			NoteCommand(command.type, command.id, "ok");
			PublishReply(replies, out, header);
			return true;
		}
	}

	// The snapshot actors, by ascending id. The pose is read back from each actor, not from the table.
	if (command.type == kQuery && command.size == 0 && bulk != nullptr) {
		TArray<std::uint32_t> ids;
		for (const auto& pair : TableActors) {
			if (IsValid(pair.Value.actor)) {
				ids.Add(pair.Key);
			}
		}
		ids.Sort();
		const std::uint32_t count = static_cast<std::uint32_t>(ids.Num());
		const std::uint64_t nbytes = QueryBytes(count);
		if (nbytes <= bulk_bytes) {
			std::memcpy(bulk, &count, sizeof(count));
			unsigned char* cursor = bulk + sizeof(count);
			for (const std::uint32_t id : ids) {
				const TableEntry& entry = TableActors[id];
				Entity snap = entry.record;
				const FVector loc = entry.actor->GetActorLocation();
				const FRotator rot = entry.actor->GetActorRotation();
				snap.position[0] = static_cast<float>(loc.X);
				snap.position[1] = static_cast<float>(loc.Y);
				snap.position[2] = static_cast<float>(loc.Z);
				snap.rotation[0] = static_cast<float>(rot.Pitch);
				snap.rotation[1] = static_cast<float>(rot.Yaw);
				snap.rotation[2] = static_cast<float>(rot.Roll);
				std::memset(snap.pad, 0, sizeof(snap.pad));
				std::memcpy(cursor, &snap, sizeof(snap));
				cursor += sizeof(snap);
			}
			Message out = Reply(command, kDone);
			out.size = sizeof(DonePayload);
			DonePayload done;
			done.bytes = static_cast<std::uint32_t>(nbytes);
			std::memcpy(out.payload, &done, sizeof(done));
			NoteCommand(command.type, command.id, "ok");
			PublishReply(replies, out, header);
			return true;
		}
	}

	if (command.type == kQuit) {
		Message out = Reply(command, kAck);
		NoteCommand(command.type, command.id, "ok");
		PublishReply(replies, out, header);
		FPlatformMisc::RequestExit(false);
		return false;
	}

	Message out = Reply(command, kErr);
	out.size = sizeof(ErrPayload);
	ErrPayload err;
	err.type = command.type;
	std::memcpy(out.payload, &err, sizeof(err));
	NoteCommand(command.type, command.id, "err");
	PublishReply(replies, out, header);
	return true;
}
