#include "session.h"

#include <cmath>
#include <cstdio>
#include <cstring>

// Sync steps with a dt that walks 0.1 .. 1.0 and repeats. Windowed, so the HUD shows the clock.
int main(int argc, char** argv) {
	SessionOptions opt;
	if (!ParseSessionArgs(argc, argv, 1, &opt)) {
		std::fprintf(stderr,
			"usage: demo_timestep --engine <root> --project <uproject> [--map <map>] [--count <n>] [--window] [--cmd]\n");
		return 1;
	}
	// The window is the point of this program. --window is accepted and changes nothing.
	opt.window = true;
	Session session;
	if (!session.Start(opt, kFlagSync, true)) {
		return 1;
	}

	// Centimeters per second at tool-half byte 0. The ack must echo it.
	constexpr float kSpeed = 100.f;
	// dt values per cycle. 10 tenths end at 1.0, the largest dt the engine accepts.
	constexpr std::uint64_t kCycle = 10;
	double sim = 0.0;
	const Stop stop = session.Loop(opt.count, [&](std::uint64_t n) {
		const float dt = static_cast<float>((n - 1) % kCycle + 1) / static_cast<float>(kCycle);
		// Before the push. The command ring's release is what publishes it.
		std::memcpy(session.ToolBulk(), &kSpeed, sizeof(kSpeed));
		StepPayload body;
		body.dt = dt;
		Message step = Order(kStep, &body, sizeof(body));
		Message reply;
		const Wait got = session.Request(&step, &reply);
		if (got == Wait::Exited) {
			return Step::Exited;
		}
		if (got != Wait::Ok || reply.type != kStepAck || reply.size != sizeof(StepAckPayload)) {
			Fail("step failed");
			return Step::Failed;
		}
		StepAckPayload ack;
		std::memcpy(&ack, reply.payload, sizeof(ack));
		if (ack.frame != static_cast<std::uint32_t>(n)) {
			Fail("step frame");
			return Step::Failed;
		}
		if (ack.speed != kSpeed) {
			Fail("step speed");
			return Step::Failed;
		}
		// Both sides add the same f32 values in double, in the same order.
		sim += static_cast<double>(dt);
		if (std::fabs(ack.sim_time - sim) > 1e-9) {
			Fail("step sim");
			return Step::Failed;
		}
		std::printf("step %u dt %.1f sim %.3f\n", ack.frame, dt, ack.sim_time);
		std::fflush(stdout);
		return Step::Next;
	});
	return session.Finish(stop);
}
