#include "World.hpp"

#include <cmath>
#include <fstream>
#include <iostream>
#include <stdexcept>

using namespace willowmere;

namespace
{
	void Check(bool condition, const char* message)
	{
		if (!condition) { throw std::runtime_error(message); }
	}
	Json Definition()
	{
		std::ifstream stream(WILLOWMERE_WORLD_FILE);
		return Json::parse(stream);
	}
	World MakeWorld()
	{
		return World(Definition(), [id = 0]() mutable { return "test-credential-" + std::to_string(++id); });
	}
	Json Hello(World& world, PeerId peer = 1, std::string resume = "")
	{
		auto reply = world.Handle(peer, Json{{"v", 1}, {"type", "hello"}, {"name", "Traveller"}, {"resume", resume}}.dump());
		Check(reply.accepted, "hello must succeed");
		return reply.packet;
	}
	bool Command(World& world, Json command, PeerId peer = 1)
	{
		command["v"] = 1;
		return world.Handle(peer, command.dump()).accepted;
	}
	void Advance(World& world, int count)
	{
		for (int i = 0; i < count; ++i) { world.Tick(); }
	}
	Json Self(World& world, PeerId peer = 1) { return world.Snapshot(peer)["players"][0]; }
	int Items(World& world, const std::string& item)
	{
		for (const auto& entry : Self(world)["inventory"]) { if (entry["item"] == item) { return entry["count"].get<int>(); } }
		return 0;
	}
	void AuthorityAndPath()
	{
		auto world = MakeWorld();
		Hello(world);
		Check(!Command(world, {{"type", "inventory"}, {"seq", 1}, {"item", "coin"}, {"count", 9999}}), "items cannot be injected");
		Check(!Command(world, {{"type", "move"}, {"seq", 1}, {"x", -8.5}, {"z", -7.5}}), "house destination rejected");
		Check(!Command(world, {{"type", "move"}, {"seq", 1}, {"x", 1e100}, {"z", 0}}), "out-of-bounds movement rejected");
		Check(Command(world, {{"type", "move"}, {"seq", 1}, {"x", -15.5}, {"z", -13.5}}), "valid move accepted");
		Point previous{.5, .5};
		for (int i = 0; i < 300; ++i)
		{
			world.Tick();
			auto player = Self(world);
			Check(world.IsWalkable({player["x"], player["z"]}), "every movement step must avoid buildings");
			Point current{player["x"], player["z"]};
			Check(std::hypot(current.x - previous.x, current.z - previous.z) <= .200001, "movement speed is server bounded");
			previous = current;
		}
		auto player = Self(world);
		Check(std::abs(player["x"].get<double>() + 15.5) < .01, "path reaches destination around house");
		Check(!Command(world, {{"type", "move"}, {"seq", 1}, {"x", 2}, {"z", 2}}), "stale sequence rejected");
		Check(!world.Handle(1, "{bad}").accepted, "malformed JSON rejected");
		Check(!world.Handle(1, std::string(3000, 'x')).accepted, "oversized packet rejected");
		Check(!world.Handle(1, R"({"v":1,"type":"move","seq":2,"x":1e999,"z":0})").accepted, "nonfinite coordinate rejected");
		Check(!Command(world, {{"type", "attack"}, {"seq", 2}, {"target", 201}, {"damage", 10000}}), "forged damage rejected");
	}
	void GatherQuestAndPersistence()
	{
		auto world = MakeWorld();
		auto welcome = Hello(world);
		Check(!world.Handle(2, Json{{"v", 1}, {"type", "hello"}, {"name", "Other"}, {"resume", welcome["resume"]}}.dump()).accepted, "duplicate active credential rejected");
		Check(Command(world, {{"type", "gather"}, {"seq", 1}, {"target", 1}}), "gather intent accepted");
		world.Tick();
		Check(Items(world, "log") == 0, "remote gather cannot grant items");
		Advance(world, 160);
		Check(Items(world, "log") == 5, "resource grants only its capacity");
		Check(world.Snapshot(1)["resources"][0]["remaining"] == 0, "shared resource depleted");
		Check(Command(world, {{"type", "talk"}, {"seq", 2}, {"target", 101}}), "talk accepted");
		Advance(world, 80);
		Check(Items(world, "coin") == 5 && Items(world, "log") == 0, "guide exchanges five logs for five coins");
		Check(Command(world, {{"type", "talk"}, {"seq", 3}, {"target", 101}}), "repeated talk accepted");
		Advance(world, 50);
		Check(Items(world, "coin") == 5, "quest reward is single-use");
		auto path = std::filesystem::temp_directory_path() / "willowmere-world-tests";
		std::filesystem::remove_all(path);
		world.Disconnect(1);
		Check(world.PlayerCount() == 0, "disconnect removes live player");
		const auto tick = world.TickCount();
		Advance(world, 300);
		Check(world.TickCount() == tick + 300, "empty world continues ticking");
		world.Save(path);
		auto restored = MakeWorld();
		restored.Load(path);
		Hello(restored, 1, welcome["resume"]);
		Check(Items(restored, "coin") == 5 && restored.Snapshot(1)["questComplete"] == true, "restart preserves profile and quest");
		Check(restored.TickCount() == world.TickCount(), "restart preserves world clock");
		Check(restored.Snapshot(1)["resources"][0]["available"] == true, "resource respawns without players");
		Hello(restored, 2);
		auto otherView = restored.Snapshot(2);
		for (const auto& player : otherView["players"])
		{
			if (player["id"] != otherView["you"]) { Check(!player.contains("inventory") && !player.contains("xp"), "other players' progress stays private"); }
		}
		std::filesystem::remove_all(path);
	}
	void CombatAndLimits()
	{
		auto world = MakeWorld();
		Hello(world);
		Check(Command(world, {{"type", "attack"}, {"seq", 1}, {"target", 201}}), "attack accepted");
		world.Tick();
		Check(world.Snapshot(1)["enemies"][0]["hp"] == 30, "remote attack cannot damage");
		Advance(world, 110);
		auto before = world.Snapshot(1)["enemies"][0]["hp"].get<int>();
		world.Tick();
		Check(world.Snapshot(1)["enemies"][0]["hp"] == before, "combat has cooldown");
		Advance(world, 100);
		Check(Items(world, "coin") == 2, "slime kill rewards once");
		Check(world.Snapshot(1)["enemies"][0]["alive"] == false, "slime dies");
		Advance(world, 300);
		Check(world.Snapshot(1)["enemies"][0]["alive"] == true, "slime respawns");
		unsigned accepted = 0;
		for (int seq = 2; seq < 200; ++seq) { accepted += Command(world, {{"type", "stop"}, {"seq", seq}}); }
		Check(accepted <= 40, "per-player rate is bounded");
		Advance(world, 20);
		Check(Command(world, {{"type", "stop"}, {"seq", 300}}), "rate limit refills without starvation");
	}
	void ReconnectCannotBypassCooldown()
	{
		auto world = MakeWorld();
		const auto welcome = Hello(world);
		Check(Command(world, {{"type", "gather"}, {"seq", 1}, {"target", 1}}), "initial gather accepted");
		for (int i = 0; i < 100 && Items(world, "log") == 0; ++i) { world.Tick(); }
		Check(Items(world, "log") == 1, "first gather completed");
		world.Disconnect(1);
		Hello(world, 1, welcome["resume"]);
		Check(Command(world, {{"type", "gather"}, {"seq", 1}, {"target", 1}}), "reconnect can resume gathering");
		world.Tick();
		Check(Items(world, "log") == 1, "reconnect cannot bypass server action cooldown");
		Advance(world, 19);
		Check(Items(world, "log") == 2, "cooldown naturally expires after reconnect");
	}
	void DeathRespawnsAndPreservesBelongings()
	{
		auto world = MakeWorld();
		Hello(world);
		bool died = false;
		int belongings = 0;
		for (int battle = 1; battle <= 10 && !died; ++battle)
		{
			belongings = Items(world, "coin");
			Check(Command(world, {{"type", "attack"}, {"seq", battle}, {"target", 201}}), "repeated fight accepted after enemy respawn");
			for (int step = 0; step < 600; ++step)
			{
				world.Tick();
				if (world.Snapshot(1)["message"].get<std::string>().find("You wake") != std::string::npos) { died = true; break; }
			}
		}
		Check(died && belongings > 0, "slime retaliation eventually defeats a player");
		const auto player = Self(world);
		Check(player["hp"] == 100 && player["x"] == .5 && player["z"] == .5, "death respawns at village with full health");
		Check(Items(world, "coin") == belongings, "death preserves prototype belongings");
	}
	void PersistenceErrorsAreVisible()
	{
		auto world = MakeWorld();
		Hello(world);
		const auto path = std::filesystem::temp_directory_path() / "willowmere-persistence-errors";
		std::filesystem::remove_all(path);
		std::filesystem::create_directory(path);
		{ std::ofstream file(path / "blocked"); file << "file cannot be directory"; }
		bool failed = false;
		try { world.Save(path / "blocked"); } catch (const std::exception&) { failed = true; }
		Check(failed, "persistence write failures must be visible");
		world.Save(path);
		{ std::ofstream file(path / "world.json"); file << "{corrupt}"; }
		auto restored = MakeWorld();
		failed = false;
		try { restored.Load(path); } catch (const std::exception&) { failed = true; }
		Check(failed && restored.PlayerCount() == 0, "corrupt storage fails closed before accepting players");
		std::filesystem::remove_all(path);
	}
	void ProximityAndRestartedCooldown()
	{
		auto world = MakeWorld();
		const auto welcome = Hello(world);
		Hello(world, 2);
		Check(Command(world, {{"type", "move"}, {"seq", 1}, {"x", 23.5}, {"z", 23.5}}, 2), "distant player movement accepted");
		Advance(world, 300);
		Check(world.Snapshot(1, 5)["players"].size() == 1, "distant actors are excluded from proximity snapshots");
		Check(world.Snapshot(1, 5)["enemies"].empty(), "distant enemy excluded from proximity snapshot");
		Check(Command(world, {{"type", "gather"}, {"seq", 1}, {"target", 1}}), "gather before restart accepted");
		for (int i = 0; i < 100 && Items(world, "log") == 0; ++i) { world.Tick(); }
		const auto path = std::filesystem::temp_directory_path() / "willowmere-restart-cooldown";
		std::filesystem::remove_all(path);
		world.Save(path);
		auto restored = MakeWorld();
		restored.Load(path);
		Hello(restored, 1, welcome["resume"]);
		Check(Command(restored, {{"type", "gather"}, {"seq", 1}, {"target", 1}}), "gather after restart accepted");
		restored.Tick();
		Check(Items(restored, "log") == 1, "restart cannot bypass profile cooldown");
		std::filesystem::remove_all(path);
	}
	void InvalidSavedIntegersFailClosed()
	{
		auto world = MakeWorld();
		Hello(world);
		const auto path = std::filesystem::temp_directory_path() / "willowmere-invalid-integers";
		std::filesystem::remove_all(path);
		world.Save(path);
		Json valid;
		{ std::ifstream input(path / "world.json"); input >> valid; }
		std::vector<Json> invalid;
		auto altered = valid; altered["tick"] = -1; invalid.push_back(altered);
		altered = valid; altered.erase("tick"); invalid.push_back(altered);
		altered = valid; altered["nextPlayer"] = 0; invalid.push_back(altered);
		altered = valid; altered["profiles"][0]["nextAction"] = -1; invalid.push_back(altered);
		altered = valid; altered["profiles"][0]["nextAction"] = std::numeric_limits<std::uint64_t>::max(); invalid.push_back(altered);
		altered = valid; altered["profiles"][0]["xp"] = 1.5; invalid.push_back(altered);
		altered = valid; altered["profiles"][0]["inventory"] = {{"coin", -1}}; invalid.push_back(altered);
		altered = valid; altered["resources"][0]["remaining"] = std::numeric_limits<std::uint64_t>::max(); invalid.push_back(altered);
		altered = valid; altered["enemy"]["readyAt"] = -1; invalid.push_back(altered);
		for (const auto& saved : invalid)
		{
			{ std::ofstream output(path / "world.json"); output << saved.dump(); }
			auto restored = MakeWorld();
			bool rejected = false;
			try { restored.Load(path); } catch (const std::exception&) { rejected = true; }
			Check(rejected && restored.TickCount() == 0, "invalid saved integer must fail before mutation");
		}
		std::filesystem::remove_all(path);
	}
	void OrdinaryRejectionsAreNotProtocolAbuse()
	{
		auto world = MakeWorld();
		Hello(world);
		for (int sequence = 1; sequence <= 12; ++sequence)
		{
			const auto reply = world.Handle(1, Json{{"v", 1}, {"type", "move"}, {"seq", sequence}, {"x", -8.5}, {"z", -7.5}}.dump());
			Check(!reply.accepted && !reply.violation, "blocked house is ordinary gameplay feedback");
		}
		const auto malformed = world.Handle(1, "{malformed}");
		Check(malformed.violation, "malformed commands count toward bounded abuse handling");
		Check(Command(world, {{"type", "stop"}, {"seq", 20}}), "ordinary rejected actions do not poison later commands");
	}
}

int main()
{
	try
	{
		AuthorityAndPath();
		GatherQuestAndPersistence();
		CombatAndLimits();
		ReconnectCannotBypassCooldown();
		DeathRespawnsAndPreservesBelongings();
		PersistenceErrorsAreVisible();
		ProximityAndRestartedCooldown();
		InvalidSavedIntegersFailClosed();
		OrdinaryRejectionsAreNotProtocolAbuse();
		std::cout << "Willowmere: authority, paths, actions, privacy, bounds and restart tests passed\n";
		return 0;
	}
	catch (const std::exception& error)
	{
		std::cerr << "FAIL: " << error.what() << '\n';
		return 1;
	}
}
