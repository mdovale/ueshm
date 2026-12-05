#include "session.h"

#include <cfloat>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace {

struct Options {
	std::string command;
	std::string exec;
	SessionOptions session;
	float dt = 0.f;
	bool sync = false;
	bool has_dt = false;
};

// Print the command line to stderr.
void Usage() {
	std::fprintf(stderr,
		"usage: uectl launch|ping|demo --engine <root> --project <uproject> [--map <map>] [--sync] [--window] [--cmd]\n"
		"       uectl step --dt <seconds> --count <n> --engine <root> --project <uproject> [--map <map>] [--window] [--cmd]\n"
		"       uectl exec <command> --engine <root> --project <uproject> [--map <map>] [--sync] [--window] [--cmd]\n");
}

// Fill `opt` from argv. False means the caller should print usage.
bool Parse(int argc, char** argv, Options* opt) {
	if (argc < 2) {
		return false;
	}
	opt->command = argv[1];
	std::vector<std::string> extra;
	for (int i = 2; i < argc; ++i) {
		const Arg taken = TakeSessionArg(argc, argv, &i, &opt->session);
		if (taken == Arg::Bad) {
			return false;
		}
		if (taken == Arg::Taken) {
			continue;
		}
		const std::string arg = argv[i];
		if (arg == "--sync") {
			opt->sync = true;
		} else if (arg == "--dt") {
			if (i + 1 >= argc) {
				return false;
			}
			++i;
			char* end = nullptr;
			const double parsed = std::strtod(argv[i], &end);
			if (end == argv[i] || *end != '\0') {
				return false;
			}
			opt->dt = static_cast<float>(parsed);
			opt->has_dt = true;
		} else {
			extra.push_back(arg);
		}
	}
	if (opt->session.engine.empty() || opt->session.project.empty()) {
		return false;
	}
	const bool has_count = opt->session.has_count;
	if (opt->command == "exec") {
		if (opt->has_dt || has_count) {
			return false;
		}
		for (const std::string& part : extra) {
			if (!opt->exec.empty()) {
				opt->exec += ' ';
			}
			opt->exec += part;
		}
		return !opt->exec.empty();
	}
	if (opt->command == "step") {
		return extra.empty() && opt->has_dt && has_count;
	}
	if (opt->has_dt || has_count) {
		return false;
	}
	return extra.empty() && (opt->command == "launch" || opt->command == "ping" || opt->command == "demo");
}

// After ue_ready: spawn, write the tool-half speed, step, then dump.
// Prints the stepped line. The caller sends QUIT. Nonzero on a failed check.
int RunStep(Session& session, float dt, std::uint32_t count) {
	// Same actors demo spawns. step fails a short count the same way.
	constexpr std::uint32_t kCount = 1000;
	constexpr float kSpacing = 100.f;
	// Centimeters per second at the start of the tool half. The ack must echo this value.
	constexpr float kSpeed = 100.f;

	SpawnPayload request;
	request.count = kCount;
	request.spacing = kSpacing;
	Message spawn = Order(kSpawn, &request, sizeof(request));
	Message reply;
	if (session.Request(&spawn, &reply) != Wait::Ok || reply.type != kAck || reply.size != sizeof(AckPayload)) {
		return Fail("spawn failed");
	}
	AckPayload spawned;
	std::memcpy(&spawned, reply.payload, sizeof(spawned));
	if (spawned.value != kCount) {
		std::fprintf(stderr, "spawned %u\n", spawned.value);
		return 1;
	}

	// Before any STEP. The plugin reads it on the end-of-frame callback for that step.
	std::memcpy(session.ToolBulk(), &kSpeed, sizeof(kSpeed));

	for (std::uint32_t n = 1; n <= count; ++n) {
		StepPayload body;
		body.dt = dt;
		Message step = Order(kStep, &body, sizeof(body));
		if (session.Request(&step, &reply) != Wait::Ok || reply.type != kStepAck ||
			reply.size != sizeof(StepAckPayload)) {
			return Fail("step failed");
		}
		StepAckPayload ack;
		std::memcpy(&ack, reply.payload, sizeof(ack));
		if (ack.frame != n || session.Head()->frame.load(std::memory_order_acquire) != ack.frame) {
			return Fail("step frame");
		}
		if (ack.speed != kSpeed) {
			return Fail("step speed");
		}
	}

	Message dump = Order(kDump);
	if (session.Request(&dump, &reply) != Wait::Ok || reply.type != kDone || reply.size != sizeof(DonePayload)) {
		return Fail("dump failed");
	}
	DonePayload done;
	std::memcpy(&done, reply.payload, sizeof(done));
	const std::uint32_t expect_bytes = 4u + kCount * 12u;
	if (done.bytes != expect_bytes || done.bytes > session.Head()->ue_bulk_bytes) {
		return Fail("dump size");
	}
	const unsigned char* cursor = session.EngineBulk();
	std::uint32_t dumped = 0;
	std::memcpy(&dumped, cursor, sizeof(dumped));
	cursor += sizeof(dumped);
	if (dumped != kCount) {
		return Fail("dump count");
	}
	const double moved = static_cast<double>(count) * kSpeed * static_cast<double>(dt);
	for (std::uint32_t i = 0; i < dumped; ++i) {
		float xyz[3];
		std::memcpy(xyz, cursor, sizeof(xyz));
		cursor += sizeof(xyz);
		const double want = static_cast<double>(i) * kSpacing + moved;
		// DUMP rounds each position to f32. Above 2^18 cm half an f32 step is already past 0.01.
		const double slack = 0.01 + std::fabs(want) * FLT_EPSILON;
		if (std::fabs(xyz[0] - want) > slack || xyz[1] != 0.f || xyz[2] != 0.f) {
			std::fprintf(stderr, "actor %u at %g %g %g\n", i, xyz[0], xyz[1], xyz[2]);
			return 1;
		}
	}
	std::printf("stepped %u\n", count);
	return 0;
}

// PING with the fixed nonce. Prints the pong line when `print` is set. Nonzero on a failed check.
int RunPing(Session& session, bool print) {
	PingPayload nonce;
	nonce.nonce = 0x55aa55aa55aa55aaull;
	Message ping = Order(kPing, &nonce, sizeof(nonce));
	Message reply;
	if (session.Request(&ping, &reply) != Wait::Ok || reply.type != kPong || reply.size != sizeof(PingPayload)) {
		return Fail("ping failed");
	}
	PingPayload got;
	std::memcpy(&got, reply.payload, sizeof(got));
	if (got.nonce != nonce.nonce) {
		return Fail("ping nonce");
	}
	if (print) {
		std::printf("pong %llx\n", static_cast<unsigned long long>(got.nonce));
	}
	return 0;
}

// CONSOLE `text`. Nonzero unless the ACK carries 1.
int RunConsole(Session& session, const std::string& text) {
	if (text.size() > kMaxPayload) {
		return Fail("command too long");
	}
	Message exec = Order(kConsole, text.data(), static_cast<std::uint32_t>(text.size()));
	Message reply;
	if (session.Request(&exec, &reply) != Wait::Ok || reply.type != kAck || reply.size != sizeof(AckPayload)) {
		return Fail("exec failed");
	}
	AckPayload ack;
	std::memcpy(&ack, reply.payload, sizeof(ack));
	if (ack.value != 1u) {
		return Fail("exec rejected");
	}
	return 0;
}

// The link, a console command, spawn, then the bulk dump. Prints the spawned line.
int RunDemo(Session& session) {
	// Actors demo must spawn and read back. Any other count fails the run.
	constexpr std::uint32_t kCount = 1000;
	// Centimeters between demo actors. The position check allows 0.01 around i times this.
	constexpr float kSpacing = 100.f;
	// The nonce has to come back before spawn or the dump can be trusted.
	if (const int rc = RunPing(session, false)) {
		return rc;
	}
	// ACK value 1 means Exec accepted the command, not merely that a reply arrived.
	if (const int rc = RunConsole(session, "stat fps")) {
		return rc;
	}

	// A short count fails the run. demo does not accept a partial spawn.
	SpawnPayload request;
	request.count = kCount;
	request.spacing = kSpacing;
	Message spawn = Order(kSpawn, &request, sizeof(request));
	Message reply;
	if (session.Request(&spawn, &reply) != Wait::Ok || reply.type != kAck || reply.size != sizeof(AckPayload)) {
		return Fail("spawn failed");
	}
	AckPayload spawned;
	std::memcpy(&spawned, reply.payload, sizeof(spawned));
	if (spawned.value != kCount) {
		std::fprintf(stderr, "spawned %u\n", spawned.value);
		return 1;
	}

	// Read positions only after DONE. That reply is what publishes the bulk bytes.
	Message dump = Order(kDump);
	if (session.Request(&dump, &reply) != Wait::Ok || reply.type != kDone || reply.size != sizeof(DonePayload)) {
		return Fail("dump failed");
	}
	DonePayload done;
	std::memcpy(&done, reply.payload, sizeof(done));
	const std::uint32_t expect_bytes = 4u + kCount * 12u;
	if (done.bytes != expect_bytes || done.bytes > session.Head()->ue_bulk_bytes) {
		return Fail("dump size");
	}
	// Engine half only. demo does not write the tool half.
	const unsigned char* cursor = session.EngineBulk();
	std::uint32_t count = 0;
	std::memcpy(&count, cursor, sizeof(count));
	cursor += sizeof(count);
	if (count != kCount) {
		return Fail("dump count");
	}
	for (std::uint32_t i = 0; i < count; ++i) {
		float xyz[3];
		std::memcpy(xyz, cursor, sizeof(xyz));
		cursor += sizeof(xyz);
		const float want = static_cast<float>(i) * kSpacing;
		if (std::fabs(xyz[0] - want) > 0.01f || xyz[1] != 0.f || xyz[2] != 0.f) {
			std::fprintf(stderr, "actor %u at %g %g %g\n", i, xyz[0], xyz[1], xyz[2]);
			return 1;
		}
	}
	std::printf("spawned %u\n", spawned.value);
	return 0;
}

}  // namespace

// Run one subcommand. Nonzero on usage errors, timeout, crash, or a failed check.
int main(int argc, char** argv) {
	// Nothing is mapped yet. A bad argv line stops here.
	Options opt;
	if (!Parse(argc, argv, &opt)) {
		Usage();
		return 1;
	}

	// Bit 0 is stored before magic. step sets it. The other commands do too only with --sync.
	// Any return after Start runs ~Session: kill a live child, then mark the region closing.
	const std::uint32_t flags = (opt.command == "step" || opt.sync) ? kFlagSync : 0;
	Session session;
	if (!session.Start(opt.session, flags)) {
		return 1;
	}

	// launch sends no orders. It prints the name and blocks until the editor exits.
	if (opt.command == "launch") {
		std::printf("%s\n", session.Name().c_str());
		std::fflush(stdout);
		return session.WaitExit();
	}

	int rc = 0;
	if (opt.command == "demo") {
		rc = RunDemo(session);
	} else if (opt.command == "ping") {
		// Same nonce as demo. The printed value is the one the plugin echoed.
		rc = RunPing(session, true);
	} else if (opt.command == "step") {
		rc = RunStep(session, opt.dt, opt.session.count);
	} else {
		// exec. The joined arguments are the raw CONSOLE payload.
		rc = RunConsole(session, opt.exec);
		if (rc == 0) {
			std::printf("ok 1\n");
		}
	}
	if (rc != 0) {
		return rc;
	}
	// ping, exec, step, and demo ask the editor to quit, then wait for exit code 0.
	return session.Quit();
}
