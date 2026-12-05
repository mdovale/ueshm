#pragma once

#include "process.h"
#include "protocol.h"
#include "shm.h"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <string>

// Budget for ue_ready, and again for process exit after QUIT. Past this the run has failed.
constexpr std::chrono::seconds kReadyWait{60};
// Budget for one push or one matching reply. Separate from the ready budget.
constexpr std::chrono::seconds kReplyWait{10};

// The flags every session program accepts. --engine and --project are required.
struct SessionOptions {
	std::filesystem::path engine;
	std::filesystem::path project;
	std::string map = "/Engine/Maps/Entry";
	std::uint32_t count = 0;
	bool window = false;
	bool cmd = false;
	bool has_count = false;
};

enum class Arg { Taken, Bad, Other };

// Consume argv[*i] and its value when it is a session flag, advancing *i past the value.
// Bad is a missing value or a --count outside 1..2^32-1. Other leaves *i alone.
Arg TakeSessionArg(int argc, char** argv, int* i, SessionOptions* opt);

// Fill `opt` from argv[first..]. False on any other argument, a bad value, or a missing --engine or --project.
bool ParseSessionArgs(int argc, char** argv, int first, SessionOptions* opt);

// Print `msg` to stderr and return 1.
int Fail(const char* msg);

// A request of `type` with `size` payload bytes copied from `payload`. The session assigns the id.
Message Order(std::uint16_t type, const void* payload = nullptr, std::uint32_t size = 0);

enum class Wait { Ok, Timeout, Exited };

// What one step of Session::Loop reports. Failed means the step already printed its line.
enum class Step { Next, Failed, Exited };

// Why Session::Loop returned. Pass it to Session::Finish.
enum class Stop { Count, Signal, Exited, Failed };

// True once SIGINT, SIGTERM, or a Windows console event has arrived. The handler only sets this flag.
bool StopRequested();

// One region and one child. The tool creates the region; the plugin only opens it.
class Session {
public:
	Session() = default;
	Session(const Session&) = delete;
	Session& operator=(const Session&) = delete;
	// Kill a child that is still running, then mark the region closing.
	~Session();

	// Create and publish the region with `flags`, launch the editor, and wait for ue_ready.
	// False after printing the failure line. Every return from main after this runs the destructor.
	// `catch_stop` installs the stop handler and starts the child in its own process group,
	// so a Ctrl-C reaches only the tool and the loop can still send QUIT.
	bool Start(const SessionOptions& opt, std::uint32_t flags, bool catch_stop = false);

	// Call `step(n)` for n = 1..count. A count of 0 runs until a stop request or the child exits.
	// The stop flag is checked before each step, so a step in flight finishes first.
	template <class Fn>
	Stop Loop(std::uint32_t count, Fn step) {
		for (std::uint64_t n = 1; count == 0 || n <= count; ++n) {
			if (StopRequested()) {
				return Stop::Signal;
			}
			const Step result = step(n);
			if (result == Step::Failed) {
				return Stop::Failed;
			}
			if (result == Step::Exited) {
				return Stop::Exited;
			}
		}
		return Stop::Count;
	}

	// main's exit code for `stop`. Count and Signal send QUIT. Exited is 0 only for status 0,
	// otherwise it prints editor exited and returns 1. Failed is 1.
	int Finish(Stop stop);

	// Assign the next id to `msg`, push it, then poll for the reply with that id.
	// Exited stores the child's status for ExitCode().
	Wait Request(Message* msg, Message* reply);

	// QUIT, require its ACK, then wait for exit code 0. Returns main's exit code after printing any failure.
	int Quit();

	// Poll until the child exits, with no budget. 0 for status 0, otherwise prints editor exited and returns 1.
	int WaitExit();

	// Status of a child that has exited. Meaningful only after a Wait::Exited.
	int ExitCode() const { return exit_code_; }
	// The logical name passed as -ShmName.
	const std::string& Name() const { return name_; }
	Header* Head() { return reinterpret_cast<Header*>(region_.Data()); }
	unsigned char* Base() { return static_cast<unsigned char*>(region_.Data()); }
	// First byte of the tool half. The tool is its only writer.
	unsigned char* ToolBulk() { return Base() + Head()->tool_bulk_off; }
	// First byte of the engine half. Read it only after the reply that publishes it.
	const unsigned char* EngineBulk() { return Base() + Head()->ue_bulk_off; }

private:
	// Sleep 10 ms until `pred`, the child exits, or `limit`. Bumps tool_heartbeat each check.
	template <class Pred>
	Wait Poll(std::chrono::milliseconds limit, Pred pred);

	ShmRegion region_;
	Process process_;
	std::string name_;
	std::uint64_t next_id_ = 1;
	int exit_code_ = 0;
};
