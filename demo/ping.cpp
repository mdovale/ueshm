#include "session.h"

#include <cstdio>
#include <cstring>

// One PING over a headless session, then QUIT. Same nonce and line as uectl ping.
int main(int argc, char** argv) {
	SessionOptions opt;
	// One request, so a step count has nothing to count.
	if (!ParseSessionArgs(argc, argv, 1, &opt) || opt.has_count) {
		std::fprintf(stderr, "usage: demo_ping --engine <root> --project <uproject> [--map <map>] [--window] [--cmd]\n");
		return 1;
	}
	Session session;
	if (!session.Start(opt, 0)) {
		return 1;
	}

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
	std::printf("pong %llx\n", static_cast<unsigned long long>(got.nonce));
	return session.Quit();
}
