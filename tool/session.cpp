#include "session.h"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <thread>
#include <vector>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#else
#include <signal.h>
#endif

namespace {

// Set from a signal handler or the console handler thread. Lock-free, so the store is async-signal-safe.
std::atomic<bool> StopFlag{false};
static_assert(std::atomic<bool>::is_always_lock_free, "stop flag must be lock-free in a signal handler");

#if defined(_WIN32)
// Runs on a console thread. The flag is all it touches. The loop sends QUIT.
BOOL WINAPI OnConsoleEvent(DWORD event) {
	switch (event) {
	case CTRL_C_EVENT:
	case CTRL_BREAK_EVENT:
	case CTRL_CLOSE_EVENT:
		StopFlag.store(true);
		return TRUE;
	default:
		return FALSE;
	}
}

void InstallStopHandler() {
	SetConsoleCtrlHandler(OnConsoleEvent, TRUE);
}
#else
// The flag is all it touches. The loop sends QUIT.
void OnSignal(int) {
	StopFlag.store(true);
}

void InstallStopHandler() {
	struct sigaction action;
	std::memset(&action, 0, sizeof(action));
	action.sa_handler = OnSignal;
	sigemptyset(&action.sa_mask);
	sigaction(SIGINT, &action, nullptr);
	sigaction(SIGTERM, &action, nullptr);
}
#endif

// First editor binary that exists under `root`, or an empty path.
// The default is UnrealEditor, which keeps the log off the terminal. --cmd selects UnrealEditor-Cmd.
std::filesystem::path EditorPath(const std::filesystem::path& root, bool cmd) {
	std::vector<std::filesystem::path> candidates;
	if (cmd) {
		candidates.push_back(root / "Engine/Binaries/Mac/UnrealEditor-Cmd");
		candidates.push_back(root / "Engine/Binaries/Win64/UnrealEditor-Cmd.exe");
		candidates.push_back(root / "Engine/Binaries/Linux/UnrealEditor-Cmd");
	} else {
		// Outside `.app/Contents/MacOS/`, macOS treats the binary as a console executable.
		candidates.push_back(root / "Engine/Binaries/Mac/UnrealEditor.app/Contents/MacOS/UnrealEditor");
		candidates.push_back(root / "Engine/Binaries/Win64/UnrealEditor.exe");
		candidates.push_back(root / "Engine/Binaries/Linux/UnrealEditor");
	}
	for (const std::filesystem::path& candidate : candidates) {
		std::error_code ec;
		if (std::filesystem::is_regular_file(candidate, ec) && !ec) {
			return candidate;
		}
	}
	return {};
}

// Logical name: ueshm- plus 8 random hex digits.
std::string MakeName() {
	std::random_device rd;
	const auto n = static_cast<std::uint32_t>(rd());
	char buf[16];
	std::snprintf(buf, sizeof(buf), "ueshm-%08x", n);
	return buf;
}

// Encode `msg` and push it once. False if the ring refuses the record.
bool Push(Ring& ring, const Message& msg) {
	unsigned char buf[16 + kMaxPayload + 8];
	const std::uint32_t occ = Encode(msg, buf, sizeof(buf));
	return occ != 0 && ring.Push(buf, occ);
}

}  // namespace

// Consume argv[*i] and its value when it is a session flag, advancing *i past the value.
// Bad is a missing value or a --count outside 1..2^32-1. Other leaves *i alone.
Arg TakeSessionArg(int argc, char** argv, int* i, SessionOptions* opt) {
	const std::string arg = argv[*i];
	const bool has_value = *i + 1 < argc;
	if (arg == "--engine" || arg == "--project" || arg == "--map") {
		if (!has_value) {
			return Arg::Bad;
		}
		const char* value = argv[++*i];
		if (arg == "--engine") {
			opt->engine = value;
		} else if (arg == "--project") {
			opt->project = value;
		} else {
			opt->map = value;
		}
		return Arg::Taken;
	}
	if (arg == "--window") {
		opt->window = true;
		return Arg::Taken;
	}
	if (arg == "--cmd") {
		opt->cmd = true;
		return Arg::Taken;
	}
	if (arg == "--count") {
		if (!has_value) {
			return Arg::Bad;
		}
		const char* value = argv[++*i];
		char* end = nullptr;
		const unsigned long long parsed = std::strtoull(value, &end, 10);
		if (end == value || *end != '\0' || value[0] == '-' || parsed == 0 || parsed > 0xffffffffull) {
			return Arg::Bad;
		}
		opt->count = static_cast<std::uint32_t>(parsed);
		opt->has_count = true;
		return Arg::Taken;
	}
	return Arg::Other;
}

// Fill `opt` from argv[first..]. False on any other argument, a bad value, or a missing --engine or --project.
bool ParseSessionArgs(int argc, char** argv, int first, SessionOptions* opt) {
	for (int i = first; i < argc; ++i) {
		if (TakeSessionArg(argc, argv, &i, opt) != Arg::Taken) {
			return false;
		}
	}
	return !opt->engine.empty() && !opt->project.empty();
}

// True once SIGINT, SIGTERM, or a Windows console event has arrived. The handler only sets this flag.
bool StopRequested() {
	return StopFlag.load();
}

// Print `msg` to stderr and return 1.
int Fail(const char* msg) {
	std::fprintf(stderr, "%s\n", msg);
	return 1;
}

// A request of `type` with `size` payload bytes copied from `payload`. The session assigns the id.
Message Order(std::uint16_t type, const void* payload, std::uint32_t size) {
	Message msg;
	msg.type = type;
	msg.size = size <= kMaxPayload ? size : kMaxPayload;
	if (payload != nullptr && msg.size != 0) {
		std::memcpy(msg.payload, payload, msg.size);
	}
	return msg;
}

// Kill a child that is still running, then mark the region closing.
Session::~Session() {
	if (process_) {
		process_.Terminate();
		process_.Wait();
	}
	if (region_) {
		Head()->state.store(kStateClosing, std::memory_order_release);
	}
}

template <class Pred>
Wait Session::Poll(std::chrono::milliseconds limit, Pred pred) {
	const auto deadline = std::chrono::steady_clock::now() + limit;
	for (;;) {
		Head()->tool_heartbeat.fetch_add(1, std::memory_order_relaxed);
		if (pred()) {
			return Wait::Ok;
		}
		if (process_.TryWait(&exit_code_)) {
			return Wait::Exited;
		}
		if (std::chrono::steady_clock::now() >= deadline) {
			return Wait::Timeout;
		}
		std::this_thread::sleep_for(std::chrono::milliseconds(10));
	}
}

// Create and publish the region with `flags`, launch the editor, and wait for ue_ready.
// False after printing the failure line. Every return from main after this runs the destructor.
// `catch_stop` installs the stop handler and starts the child in its own process group,
// so a Ctrl-C reaches only the tool and the loop can still send QUIT.
bool Session::Start(const SessionOptions& opt, std::uint32_t flags, bool catch_stop) {
	const std::filesystem::path editor = EditorPath(opt.engine, opt.cmd);
	if (editor.empty()) {
		Fail("editor not found");
		return false;
	}
	// Absolute path. The editor resolves a relative .uproject from its binary directory.
	std::error_code ec;
	const std::filesystem::path project = std::filesystem::absolute(opt.project, ec);
	if (ec) {
		Fail("project path");
		return false;
	}

	// Publish the header before the child exists. The plugin waits on magic.
	// `flags` is stored before that release.
	name_ = MakeName();
	region_ = ShmRegion::Create(name_, kDefaultBytes);
	if (!region_ || !InitRegion(region_.Data(), region_.Size(), flags)) {
		Fail("create failed");
		return false;
	}

	// -ShmName is the logical name. The plugin opens that object; it does not create it.
	// --window is the only launch that can draw. Headless keeps -nullrhi, so spawn does not load a mesh.
	// The exec pins a cheat cvar. A project ini entry is ignored.
	std::vector<std::string> launch = {
		editor.string(),
		project.string(),
		opt.map,
		"-game",
	};
	if (!opt.window) {
		launch.push_back("-nullrhi");
		// Headless keeps this. A windowed Cmd launch with it never came forward.
		launch.push_back("-unattended");
	} else {
		// The game default is windowed-fullscreen at the desktop size.
		// These three keep the client at 1024 by 768.
		launch.push_back("-windowed");
		launch.push_back("-ResX=1024");
		launch.push_back("-ResY=768");
	}
	launch.push_back("-nosplash");
	launch.push_back("-nopause");
	// --cmd prints the engine log on this terminal. The default launch stays quiet.
	// Linux writes the log unless -nostdout is set.
	if (opt.cmd) {
		launch.push_back("-stdout");
	} else {
		launch.push_back("-nostdout");
	}
	launch.push_back("-ExecCmds=t.IdleWhenNotForeground 0");
	launch.push_back("-ShmName=" + name_);
	// Before the child exists. A stop that arrives during the ready wait is seen by the first Loop check.
	if (catch_stop) {
		InstallStopHandler();
	}
	process_ = Process::Launch(launch, catch_stop);
	if (!process_) {
		Fail("launch failed");
		return false;
	}

	// state becomes 1 only after a Game or PIE world exists.
	const Wait ready =
		Poll(kReadyWait, [&] { return Head()->state.load(std::memory_order_acquire) == kStateUeReady; });
	if (ready == Wait::Timeout) {
		Fail("ready timeout");
		return false;
	}
	if (ready == Wait::Exited) {
		std::fprintf(stderr, "editor exited %d\n", exit_code_);
		return false;
	}
	return true;
}

// Assign the next id to `msg`, push it, then poll for the reply with that id.
// Exited stores the child's status for ExitCode().
Wait Session::Request(Message* msg, Message* reply) {
	msg->id = next_id_++;
	Ring commands(Base() + Head()->cmd_off);
	Ring replies(Base() + Head()->rsp_off);
	// A push that cannot find room retries until the reply budget expires.
	const Wait pushed = Poll(kReplyWait, [&] { return Push(commands, *msg); });
	if (pushed != Wait::Ok) {
		return pushed;
	}
	// A popped reply with another id is dropped and the wait continues.
	return Poll(kReplyWait, [&] {
		unsigned char buf[16 + kMaxPayload];
		std::uint32_t size = 0;
		if (!replies.Pop(buf, sizeof(buf), &size)) {
			return false;
		}
		return Decode(buf, size, reply) && reply->id == msg->id;
	});
}

// QUIT, require its ACK, then wait for exit code 0. Returns main's exit code after printing any failure.
int Session::Quit() {
	Message quit = Order(kQuit);
	Message ack;
	if (Request(&quit, &ack) != Wait::Ok || ack.type != kAck) {
		return Fail("quit failed");
	}
	const Wait gone = Poll(kReadyWait, [] { return false; });
	if (gone != Wait::Exited) {
		return Fail("editor hung");
	}
	if (exit_code_ != 0) {
		std::fprintf(stderr, "editor exited %d\n", exit_code_);
		return 1;
	}
	return 0;
}

// main's exit code for `stop`. Count and Signal send QUIT. Exited is 0 only for status 0,
// otherwise it prints editor exited and returns 1. Failed is 1.
int Session::Finish(Stop stop) {
	switch (stop) {
	case Stop::Count:
	case Stop::Signal:
		return Quit();
	case Stop::Exited:
		if (exit_code_ != 0) {
			std::fprintf(stderr, "editor exited %d\n", exit_code_);
			return 1;
		}
		return 0;
	case Stop::Failed:
		break;
	}
	return 1;
}

// Poll until the child exits, with no budget. 0 for status 0, otherwise prints editor exited and returns 1.
int Session::WaitExit() {
	for (;;) {
		Head()->tool_heartbeat.fetch_add(1, std::memory_order_relaxed);
		if (process_.TryWait(&exit_code_)) {
			break;
		}
		std::this_thread::sleep_for(std::chrono::milliseconds(10));
	}
	if (exit_code_ != 0) {
		std::fprintf(stderr, "editor exited %d\n", exit_code_);
		return 1;
	}
	return 0;
}
