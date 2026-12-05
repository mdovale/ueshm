#include "session.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

namespace {

// Fixed step, in seconds. Inside the (0, 1] range the engine accepts.
constexpr float kDt = 1.f / 30.f;
// Steps between cone changes. A cone is added on each multiple and removed one period later.
constexpr std::uint64_t kConePeriod = 120;
// Ids below this are the three fixed entities. Cone ids start here and never repeat.
constexpr std::uint32_t kConeBase = 100;
// QUERY must return each position within this many centimeters of the table the tool sent.
constexpr float kPoseSlack = 0.01f;
// Rotation slack in degrees, after both sides are wrapped into (-180, 180].
constexpr float kAngleSlack = 0.01f;
constexpr double kPi = 3.14159265358979323846;

// The scene the tool owns. The engine only applies what Write publishes.
struct Scene {
	Entity cube{};
	Entity cylinder{};
	Entity sphere{};
	Entity cone{};
	bool has_cone = false;
	double sphere_angle = 0.0;
	double camera_angle = 0.0;
};

Entity Make(std::uint32_t id, std::uint32_t shape, std::uint32_t rgba) {
	Entity e;
	std::memset(&e, 0, sizeof(e));
	e.id = id;
	e.shape = shape;
	e.rgba = rgba;
	return e;
}

// Degrees wrapped into (-180, 180], the range the engine reads a rotation back in.
double Wrap(double degrees) {
	double d = std::fmod(degrees, 360.0);
	if (d > 180.0) {
		d -= 360.0;
	} else if (d <= -180.0) {
		d += 360.0;
	}
	return d;
}

// Advance one step of `dt`. The tool integrates velocity; the engine does not.
void Integrate(Scene* scene, std::uint64_t n, double dt) {
	// Cube: X at its velocity, turning back at +-300 cm so it stays in frame.
	Entity& cube = scene->cube;
	cube.position[0] += static_cast<float>(cube.velocity[0] * dt);
	if (std::fabs(cube.position[0]) > 300.f) {
		cube.position[0] = cube.position[0] > 0.f ? 300.f : -300.f;
		cube.velocity[0] = -cube.velocity[0];
	}

	// Cylinder: 90 degrees per second in yaw, kept in [0, 360) so f32 keeps its precision.
	Entity& cylinder = scene->cylinder;
	cylinder.rotation[1] = static_cast<float>(std::fmod(cylinder.rotation[1] + 90.0 * dt, 360.0));

	// Sphere: radius 350 around the origin at 0.6 rad/s. Velocity is the tangent.
	constexpr double kRadius = 350.0;
	constexpr double kRate = 0.6;
	scene->sphere_angle = std::fmod(scene->sphere_angle + kRate * dt, 2.0 * kPi);
	Entity& sphere = scene->sphere;
	sphere.position[0] = static_cast<float>(kRadius * std::cos(scene->sphere_angle));
	sphere.position[1] = static_cast<float>(kRadius * std::sin(scene->sphere_angle));
	sphere.velocity[0] = static_cast<float>(-kRadius * kRate * std::sin(scene->sphere_angle));
	sphere.velocity[1] = static_cast<float>(kRadius * kRate * std::cos(scene->sphere_angle));

	// One revolution a minute.
	scene->camera_angle = std::fmod(scene->camera_angle + 2.0 * kPi / 60.0 * dt, 2.0 * kPi);

	// The cone from the last multiple is removed, and a new id takes its place.
	if (n % kConePeriod == 0) {
		const std::uint32_t k = static_cast<std::uint32_t>(n / kConePeriod);
		const double at = static_cast<double>(k) * kPi / 3.0;
		scene->cone = Make(kConeBase + k, kShapeCone, 0xffd040ffu);
		scene->cone.position[0] = static_cast<float>(200.0 * std::cos(at));
		scene->cone.position[1] = static_cast<float>(200.0 * std::sin(at));
		scene->cone.position[2] = 150.f;
		scene->has_cone = true;
	}
}

// The records Write publishes, in id order.
std::vector<Entity> Records(const Scene& scene) {
	std::vector<Entity> out = {scene.cube, scene.cylinder, scene.sphere};
	if (scene.has_cone) {
		out.push_back(scene.cone);
	}
	return out;
}

// Records, then the prefix, at tool-half byte 64. The STEP push that follows is the fence.
void Write(Session& session, const Scene& scene, const std::vector<Entity>& records) {
	TablePrefix prefix;
	std::memset(&prefix, 0, sizeof(prefix));
	prefix.magic = kTableMagic;
	prefix.count = static_cast<std::uint32_t>(records.size());
	prefix.camera_position[0] = static_cast<float>(900.0 * std::cos(scene.camera_angle));
	prefix.camera_position[1] = static_cast<float>(900.0 * std::sin(scene.camera_angle));
	prefix.camera_position[2] = 400.f;
	prefix.camera_valid = 1;
	unsigned char* table = session.ToolBulk() + kTableOff;
	std::memcpy(table + sizeof(prefix), records.data(), records.size() * sizeof(Entity));
	std::memcpy(table, &prefix, sizeof(prefix));
}

// QUERY after the last step. Each id, shape, and color must match, and each pose must be within slack.
int Check(Session& session, const std::vector<Entity>& want) {
	Message query = Order(kQuery);
	Message reply;
	if (session.Request(&query, &reply) != Wait::Ok || reply.type != kDone || reply.size != sizeof(DonePayload)) {
		return Fail("query failed");
	}
	DonePayload done;
	std::memcpy(&done, reply.payload, sizeof(done));
	const auto count = static_cast<std::uint32_t>(want.size());
	if (done.bytes != QueryBytes(count) || done.bytes > session.Head()->ue_bulk_bytes) {
		return Fail("query size");
	}
	std::uint32_t got_count = 0;
	std::memcpy(&got_count, session.EngineBulk(), sizeof(got_count));
	if (got_count != count) {
		return Fail("query count");
	}
	for (std::uint32_t i = 0; i < count; ++i) {
		Entity got;
		std::memcpy(&got, session.EngineBulk() + sizeof(got_count) + i * sizeof(Entity), sizeof(got));
		const Entity& w = want[i];
		bool ok = got.id == w.id && got.shape == w.shape && got.rgba == w.rgba;
		for (int k = 0; k < 3; ++k) {
			ok = ok && std::fabs(got.position[k] - w.position[k]) <= kPoseSlack;
			ok = ok && std::fabs(Wrap(static_cast<double>(got.rotation[k]) - w.rotation[k])) <= kAngleSlack;
		}
		if (!ok) {
			std::fprintf(stderr,
				"entity %u at %g %g %g rot %g %g %g\n",
				got.id,
				got.position[0],
				got.position[1],
				got.position[2],
				got.rotation[0],
				got.rotation[1],
				got.rotation[2]);
			return 1;
		}
	}
	std::printf("queried %u\n", count);
	return 0;
}

}  // namespace

// A cube, a cylinder, a sphere, a cone that comes and goes, and an orbiting camera, all owned by the tool.
int main(int argc, char** argv) {
	SessionOptions opt;
	if (!ParseSessionArgs(argc, argv, 1, &opt)) {
		std::fprintf(stderr,
			"usage: demo_meshes --engine <root> --project <uproject> [--map <map>] [--count <n>] [--window] [--cmd]\n");
		return 1;
	}
	// The window is the point of this program. --window is accepted and changes nothing.
	opt.window = true;
	Session session;
	if (!session.Start(opt, kFlagSync, true)) {
		return 1;
	}

	Scene scene;
	scene.cube = Make(1, kShapeCube, 0xe04040ffu);
	scene.cube.position[1] = -250.f;
	scene.cube.velocity[0] = 120.f;
	scene.cylinder = Make(2, kShapeCylinder, 0x4080e0ffu);
	scene.sphere = Make(3, kShapeSphere, 0x40d060ffu);
	scene.sphere.position[2] = 100.f;

	std::vector<Entity> sent;
	const Stop stop = session.Loop(opt.count, [&](std::uint64_t n) {
		Integrate(&scene, n, static_cast<double>(kDt));
		sent = Records(scene);
		Write(session, scene, sent);
		StepPayload body;
		body.dt = kDt;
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
		std::printf("entities %zu step %u\n", sent.size(), ack.frame);
		std::fflush(stdout);
		return Step::Next;
	});
	// Only a run that took all --count steps checks the snapshot. A forever run does not query.
	if (stop == Stop::Count) {
		if (const int rc = Check(session, sent)) {
			return rc;
		}
	}
	return session.Finish(stop);
}
