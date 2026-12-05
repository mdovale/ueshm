#include "Commands.h"
#include "ShmHud.h"
#include "ShmTimeStep.h"

#include "CoreMinimal.h"
#include "Containers/Ticker.h"
#include "Engine/Engine.h"
#include "Engine/GameViewportClient.h"
#include "Engine/LocalPlayer.h"
#include "Engine/World.h"
#include "GameFramework/PlayerController.h"
#include "HAL/IConsoleManager.h"
#include "Misc/App.h"
#include "Misc/CommandLine.h"
#include "Misc/Parse.h"
#include "Modules/ModuleManager.h"
#include "UObject/WeakObjectPtr.h"

#include <string>

#include "shm.h"

#if PLATFORM_WINDOWS
#include "shm_win.cpp"
#else
#include "shm_posix.cpp"
#endif

DEFINE_LOG_CATEGORY_STATIC(LogUEShmBridge, Log, All);

// A focused game viewport hides the cursor, and permanent capture grabs the pointer on activate.
// Show it and drop that capture once the controller, its local player, and the viewport widget exist.
static bool ShowWindowCursor(UWorld* world)
{
	if (world == nullptr) {
		return false;
	}
	APlayerController* controller = world->GetFirstPlayerController();
	UGameViewportClient* viewport = world->GetGameViewport();
	if (controller == nullptr || viewport == nullptr || !viewport->GetGameViewportWidget().IsValid()) {
		return false;
	}
	// SetInputMode no-ops until the controller has a local player, and the capture would stay held.
	if (Cast<ULocalPlayer>(controller->Player) == nullptr) {
		return false;
	}
	controller->SetShowMouseCursor(true);
	FInputModeGameAndUI mode;
	mode.SetLockMouseToViewportBehavior(EMouseLockMode::DoNotLock);
	mode.SetHideCursorDuringCapture(false);
	controller->SetInputMode(mode);
	// SetInputMode leaves CaptureDuringMouseDown. The next focus would capture again.
	viewport->SetMouseCaptureMode(EMouseCaptureMode::NoCapture);
	viewport->SetMouseLockMode(EMouseLockMode::DoNotLock);
	viewport->SetHideCursorDuringCapture(false);
	return true;
}

class FUEShmBridgeModule : public IModuleInterface
{
public:
	// Open -ShmName and register the ticker. No name, or a failed open, registers nothing.
	void StartupModule() override
	{
		FString value;
		if (!FParse::Value(FCommandLine::Get(), TEXT("-ShmName="), value)) {
			return;
		}
		const auto converted = StringCast<ANSICHAR>(*value);
		Region = ShmRegion::Open(std::string(converted.Get(), static_cast<std::size_t>(converted.Length())));
		if (!Region) {
			UE_LOG(LogUEShmBridge, Error, TEXT("open failed"));
			return;
		}
		Ticker = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateRaw(this, &FUEShmBridgeModule::Tick));
	}

	// Remove the ticker. Drop the sync clock if this session installed one.
	void ShutdownModule() override
	{
		if (Ticker.IsValid()) {
			FTSTicker::RemoveTicker(Ticker);
		}
		// The engine may already have destroyed the clock. Get() is null then.
		if (UShmTimeStep* step = TimeStep.Get()) {
			step->RemoveFromRoot();
			if (GEngine != nullptr) {
				GEngine->SetCustomTimeStep(nullptr);
			}
		}
		TimeStep.Reset();
	}

private:
	// Bump the heartbeat and publish ue_ready once. Stays registered.
	// Sync mode does not pop. The custom timestep is the only consumer then.
	bool Tick(float)
	{
		// Before the header check. This callback runs once per engine loop, idle or stepped.
		NoteRenderDelta();
		auto* header = reinterpret_cast<Header*>(Region.Data());
		if (header->magic.load(std::memory_order_acquire) != kMagic || header->version != kVersion) {
			return true;
		}
		header->ue_heartbeat.fetch_add(1, std::memory_order_relaxed);

		if (!bIdlePinned) {
			// If this stays 1, an unfocused -game process skips the world tick after STEP was consumed.
			if (IConsoleVariable* idle = IConsoleManager::Get().FindConsoleVariable(TEXT("t.IdleWhenNotForeground"))) {
				idle->Set(0, ECVF_SetByCode);
				bIdlePinned = true;
			}
		}

		// Published with magic. A free-running session leaves the bit clear and never installs this.
		const bool bSync = (header->flags & kFlagSync) != 0;
		if (bSync && !TimeStep.IsValid() && GEngine != nullptr) {
			UShmTimeStep* created = NewObject<UShmTimeStep>(GEngine);
			created->AddToRoot();
			created->Attach(Region.Data());
			TimeStep = created;
			if (!GEngine->SetCustomTimeStep(created)) {
				UE_LOG(LogUEShmBridge, Error, TEXT("timestep init failed"));
			}
		}

		UWorld* world = FindGameWorld();
		if (!bReady) {
			if (!world) {
				return true;
			}
			// Before the store. A cold cube load sits in the tool's ready wait, not the reply wait.
			WarmWindowMesh();
			header->state.store(kStateUeReady, std::memory_order_release);
			bReady = true;
			UE_LOG(LogUEShmBridge, Display, TEXT("ueshm ready"));
		}
		if (world != nullptr && !bHud) {
			AShmHud* hud = nullptr;
			if (APlayerController* controller = world->GetFirstPlayerController()) {
				controller->ClientSetHUD(AShmHud::StaticClass());
				hud = Cast<AShmHud>(controller->GetHUD());
			}
			if (hud == nullptr) {
				if (!bHudWaitLogged) {
					UE_LOG(LogUEShmBridge, Display, TEXT("ueshm hud waiting"));
					bHudWaitLogged = true;
				}
			} else {
				hud->Attach(Region.Data());
				bHud = true;
				UE_LOG(LogUEShmBridge, Display, TEXT("ueshm hud"));
			}
		}
		// Headless has no pointer to show. A missing widget is tried again next tick.
		if (!bCursor) {
			if (!FApp::CanEverRender()) {
				bCursor = true;
			} else if (ShowWindowCursor(world)) {
				bCursor = true;
			}
		}
		if (!world || bSync) {
			return true;
		}

		auto* base = static_cast<unsigned char*>(Region.Data());
		Ring commands(base + header->cmd_off);
		Ring replies(base + header->rsp_off);
		for (int i = 0; i < 64; ++i) {
			unsigned char buf[16 + kMaxPayload];
			std::uint32_t size = 0;
			if (!commands.Pop(buf, sizeof(buf), &size)) {
				break;
			}
			Message command;
			if (!Decode(buf, size, &command)) {
				break;
			}
			// Low 32 bits. The ring id stays 64-bit. DrawHUD reads this mirror; it is not the fence.
			header->last_cmd_type = command.type;
			header->last_cmd_id = static_cast<std::uint32_t>(command.id);
			if (!DispatchCommand(
					command, replies, world, base + header->ue_bulk_off, header->ue_bulk_bytes, header)) {
				break;
			}
		}
		return true;
	}

	ShmRegion Region;
	FTSTicker::FDelegateHandle Ticker;
	TWeakObjectPtr<UShmTimeStep> TimeStep;
	bool bReady = false;
	bool bHud = false;
	bool bHudWaitLogged = false;
	bool bCursor = false;
	bool bIdlePinned = false;
};

IMPLEMENT_MODULE(FUEShmBridgeModule, UEShmBridge)
