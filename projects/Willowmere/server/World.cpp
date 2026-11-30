#include "World.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <queue>
#include <set>
#include <stdexcept>

namespace willowmere
{
	std::string SecureToken();
	namespace
	{
		constexpr double kReach = 1.6;
		constexpr double kStep = 4.0 / World::kRate;
		double Distance(Point a, Point b) { return std::hypot(a.x - b.x, a.z - b.z); }
		Point Position(const Json& value) { return {value.at("x").get<double>(), value.at("z").get<double>()}; }
		bool Keys(const Json& packet, std::initializer_list<std::string_view> allowed)
		{
			if (packet.size() != allowed.size()) { return false; }
			for (const auto& key : allowed) { if (!packet.contains(std::string(key))) { return false; } }
			return true;
		}
		bool Integer(const Json& value) { return value.is_number_integer() && !value.is_boolean(); }
	}

	World::World(Json definition, TokenFactory factory) : m_definition(std::move(definition)), m_token_factory(factory ? std::move(factory) : SecureToken)
	{
		if (m_definition.at("version") != 1) { throw std::runtime_error("Unsupported world version"); }
		const auto& bounds = m_definition.at("bounds");
		const double cell = bounds.at("cellSize");
		const double width = bounds.at("maxX").get<double>() - bounds.at("minX").get<double>();
		const double depth = bounds.at("maxZ").get<double>() - bounds.at("minZ").get<double>();
		if (!std::isfinite(cell) || cell <= 0 || !std::isfinite(width) || !std::isfinite(depth) || width <= 0 || depth <= 0 || width / cell > 256 || depth / cell > 256)
		{
			throw std::runtime_error("World grid must fit within 256 by 256 cells");
		}
		m_spawn = Position(m_definition.at("spawn"));
		m_guide = Position(m_definition.at("guide"));
		m_guide_id = m_definition.at("guide").at("id");
		std::set<int> ids{m_guide_id};
		for (const auto& value : m_definition.at("resources"))
		{
			Resource resource;
			resource.id = value.at("id");
			resource.kind = value.at("kind");
			resource.position = Position(value);
			resource.capacity = resource.remaining = value.at("capacity");
			const auto seconds = value.at("respawnSeconds").get<int>();
			if (!ids.insert(resource.id).second || !IsWalkable(resource.position) || resource.capacity < 1 || resource.capacity > 100 || seconds < 1 || seconds > 3600 || (resource.kind != "tree" && resource.kind != "ore"))
			{
				throw std::runtime_error("Invalid resource definition");
			}
			resource.respawnTicks = static_cast<std::uint64_t>(seconds) * kRate;
			m_resources.push_back(std::move(resource));
		}
		const auto& slime = m_definition.at("slime");
		m_enemy.id = slime.at("id");
		m_enemy.position = Position(slime);
		m_enemy.hp = m_enemy.maxHp = slime.at("hp");
		m_enemy.respawnTicks = slime.at("respawnSeconds").get<std::uint64_t>() * kRate;
		if (!ids.insert(m_enemy.id).second || !IsWalkable(m_spawn) || !IsWalkable(m_guide) || !IsWalkable(m_enemy.position) || m_enemy.hp < 1 || m_enemy.hp > 1000 || m_enemy.respawnTicks < kRate || m_enemy.respawnTicks > 3600 * kRate)
		{
			throw std::runtime_error("Invalid actor definition");
		}
	}

	bool World::IsWalkable(Point point) const
	{
		const auto& bounds = m_definition.at("bounds");
		if (!std::isfinite(point.x) || !std::isfinite(point.z) || point.x < bounds.at("minX").get<double>() || point.x >= bounds.at("maxX").get<double>() || point.z < bounds.at("minZ").get<double>() || point.z >= bounds.at("maxZ").get<double>()) { return false; }
		for (const auto& building : m_definition.at("buildings"))
		{
			if (point.x >= building.at("minX").get<double>() && point.x < building.at("maxX").get<double>() && point.z >= building.at("minZ").get<double>() && point.z < building.at("maxZ").get<double>()) { return false; }
		}
		return true;
	}

	std::vector<Point> World::FindPath(Point from, Point to, double reach) const
	{
		if (!IsWalkable(from) || !IsWalkable(to)) { return {}; }
		if (Distance(from, to) <= reach) { return {from}; }
		const auto& bounds = m_definition.at("bounds");
		const double minX = bounds.at("minX"), minZ = bounds.at("minZ"), cell = bounds.at("cellSize");
		const int width = static_cast<int>(std::ceil((bounds.at("maxX").get<double>() - minX) / cell));
		const int height = static_cast<int>(std::ceil((bounds.at("maxZ").get<double>() - minZ) / cell));
		auto index = [&](Point point) { return static_cast<int>((point.z - minZ) / cell) * width + static_cast<int>((point.x - minX) / cell); };
		auto center = [&](int id) { return Point{minX + (id % width + .5) * cell, minZ + (id / width + .5) * cell}; };
		const int start = index(from), destination = index(to);
		auto heuristic = [&](int id) { return std::abs(id % width - destination % width) + std::abs(id / width - destination / width); };
		using Node = std::pair<int, int>;
		std::priority_queue<Node, std::vector<Node>, std::greater<>> open;
		std::vector<int> costs(width * height, std::numeric_limits<int>::max()), parent(width * height, -1);
		costs[start] = 0;
		open.emplace(heuristic(start), start);
		int found = -1;
		while (!open.empty())
		{
			const auto [score, current] = open.top();
			open.pop();
			if (score != costs[current] + heuristic(current)) { continue; }
			if ((reach == 0 && current == destination) || (reach > 0 && Distance(center(current), to) <= reach)) { found = current; break; }
			const int x = current % width, z = current / width;
			for (auto [dx, dz] : {std::pair{1, 0}, {0, 1}, {-1, 0}, {0, -1}})
			{
				const int nx = x + dx, nz = z + dz;
				if (nx < 0 || nz < 0 || nx >= width || nz >= height) { continue; }
				const int next = nz * width + nx;
				if (!IsWalkable(center(next)) || costs[current] + 1 >= costs[next]) { continue; }
				parent[next] = current;
				costs[next] = costs[current] + 1;
				open.emplace(costs[next] + heuristic(next), next);
			}
		}
		if (found < 0) { return {}; }
		std::vector<Point> path;
		for (int current = found; current != start; current = parent[current]) { path.push_back(center(current)); }
		path.push_back(center(start));
		std::reverse(path.begin(), path.end());
		if (reach == 0) { path.push_back(to); }
		return path;
	}

	Reply World::Hello(PeerId peer, const Json& packet)
	{
		if (m_sessions.contains(peer)) { return {false, "Already joined", {}}; }
		if (!Keys(packet, {"v", "type", "name", "resume"}) || !packet["name"].is_string() || !packet["resume"].is_string()) { return {false, "Invalid hello", {}}; }
		const auto name = packet["name"].get<std::string>();
		auto token = packet["resume"].get<std::string>();
		if (name.empty() || name.size() > 32 || token.size() > 128 || std::any_of(name.begin(), name.end(), [](unsigned char c) { return c < 32 || c == 127; })) { return {false, "Invalid name or credential", {}}; }
		if (!token.empty())
		{
			if (!m_profiles.contains(token)) { return {false, "Unknown reconnect credential", {}}; }
			for (const auto& [id, session] : m_sessions) { if (session.token == token) { return {false, "Profile already connected", {}}; } }
		}
		else
		{
			if (m_profiles.size() >= 10000) { return {false, "Profile storage capacity reached", {}}; }
			for (int attempt = 0; attempt < 8; ++attempt)
			{
				token = m_token_factory();
				if (token.size() >= 16 && token.size() <= 128 && !m_profiles.contains(token)) { break; }
				token.clear();
			}
			if (token.empty()) { throw std::runtime_error("Unable to allocate unique reconnect credential"); }
			Profile profile;
			profile.id = m_next_id++;
			profile.name = name;
			profile.position = m_spawn;
			m_profiles.emplace(token, std::move(profile));
		}
		Session session;
		session.token = token;
		session.window = m_tick / kRate;
		m_sessions.emplace(peer, std::move(session));
		return {true, {}, {{"v", 1}, {"type", "welcome"}, {"player", m_profiles.at(token).id}, {"resume", token}, {"tick", m_tick}, {"rate", kRate}}};
	}

	Reply World::Handle(PeerId peer, std::string_view bytes)
	{
		auto active = m_sessions.find(peer);
		if (active != m_sessions.end())
		{
			auto& session = active->second;
			if (session.window != m_tick / kRate) { session.window = m_tick / kRate; session.commands = 0; }
			if (++session.commands > 40) { return {false, "Command rate exceeded", {}}; }
		}
		if (bytes.empty() || bytes.size() > kMaxCommandBytes || bytes.find('\0') != std::string_view::npos) { return {false, "Command size or encoding rejected", {}}; }
		try
		{
			const auto packet = Json::parse(bytes.begin(), bytes.end(), [](int depth, Json::parse_event_t, Json&) { if (depth > 8) { throw std::runtime_error("JSON nesting limit"); } return true; });
			if (!packet.is_object() || !packet.contains("v") || !Integer(packet["v"]) || packet["v"] != 1 || !packet.contains("type") || !packet["type"].is_string()) { return {false, "Protocol version/type rejected", {}}; }
			const auto type = packet["type"].get<std::string>();
			if (type == "hello") { return Hello(peer, packet); }
			if (active == m_sessions.end()) { return {false, "Send hello before commands", {}}; }
			auto& session = active->second;
			if (!packet.contains("seq") || !Integer(packet["seq"]) || (packet["seq"].is_number_integer() && !packet["seq"].is_number_unsigned() && packet["seq"].get<std::int64_t>() <= 0)) { return {false, "Invalid command sequence", {}}; }
			const auto sequence = packet["seq"].get<std::uint64_t>();
			if (sequence <= session.sequence) { return {false, "Stale command sequence", {}}; }
			auto& profile = m_profiles.at(session.token);
			Point destination;
			int target = 0;
			if (type == "stop")
			{
				if (!Keys(packet, {"v", "type", "seq"})) { return {false, "Unexpected stop fields", {}}; }
				Stop(session);
				session.sequence = sequence;
				return {true, {}, {}};
			}
			if (type == "move")
			{
				if (!Keys(packet, {"v", "type", "seq", "x", "z"}) || !packet["x"].is_number() || !packet["z"].is_number()) { return {false, "Invalid move fields", {}}; }
				destination = Position(packet);
			}
			else if (type == "gather" || type == "talk" || type == "attack")
			{
				if (!Keys(packet, {"v", "type", "seq", "target"}) || !Integer(packet["target"]) || packet["target"].get<std::int64_t>() < 1 || packet["target"].get<std::uint64_t>() > 1000000) { return {false, "Invalid interaction fields", {}}; }
				target = packet["target"].get<int>();
				if (type == "talk" && target == m_guide_id) { destination = m_guide; }
				else if (type == "attack" && target == m_enemy.id && m_enemy.hp > 0) { destination = m_enemy.position; }
				else if (type == "gather")
				{
					auto resource = std::find_if(m_resources.begin(), m_resources.end(), [target](const Resource& value) { return value.id == target; });
					if (resource == m_resources.end() || resource->remaining <= 0) { return {false, "Resource unavailable", {}, false}; }
					destination = resource->position;
				}
				else { return {false, "Unknown or unavailable target", {}, false}; }
			}
			else { return {false, "Unknown command", {}}; }
			auto path = FindPath(profile.position, destination, type == "move" ? 0 : kReach);
			if (path.empty()) { return {false, "Destination blocked or unreachable", {}, false}; }
			session.action = type == "move" ? "walking" : type;
			session.target = target;
			session.path = std::move(path);
			session.waypoint = 0;
			session.sequence = sequence;
			return {true, {}, {}};
		}
		catch (const Json::exception&) { return {false, "Malformed JSON command", {}}; }
		catch (const std::runtime_error& error) { return {false, error.what(), {}}; }
	}

	void World::Stop(Session& session)
	{
		session.action = "idle";
		session.path.clear();
		session.waypoint = 0;
		session.target = 0;
	}

	void World::Interact(Profile& profile, Session& session)
	{
		if (m_tick < profile.nextAction) { return; }
		if (session.action == "gather")
		{
			auto resource = std::find_if(m_resources.begin(), m_resources.end(), [&](const Resource& value) { return value.id == session.target; });
			if (resource == m_resources.end() || resource->remaining <= 0) { session.message = "That resource is resting. Try another node."; Stop(session); return; }
			if (Distance(profile.position, resource->position) > kReach) { return; }
			--resource->remaining;
			const std::string item = resource->kind == "tree" ? "log" : "ore";
			++profile.inventory[item];
			profile.xp += resource->kind == "tree" ? 10 : 15;
			session.message = "Gathered one " + item + ".";
			profile.nextAction = m_tick + kRate;
			if (resource->remaining == 0) { resource->readyAt = m_tick + resource->respawnTicks; Stop(session); }
		}
		else if (session.action == "talk" && Distance(profile.position, m_guide) <= kReach)
		{
			if (profile.questComplete) { session.message = "Elowen: Thank you again! The village remembers your help."; }
			else if (profile.inventory["log"] >= 5)
			{
				profile.inventory["log"] -= 5;
				profile.inventory["coin"] += 5;
				profile.xp += 50;
				profile.questComplete = true;
				session.message = "Elowen: Five logs! Here are five coins. Quest complete.";
			}
			else { session.message = "Elowen: Bring me five logs to help repair the village. I will give you five coins."; }
			profile.nextAction = m_tick + kRate;
			Stop(session);
		}
		else if (session.action == "attack")
		{
			if (m_enemy.hp <= 0) { Stop(session); return; }
			if (Distance(profile.position, m_enemy.position) > kReach) { return; }
			m_enemy.hp = std::max(0, m_enemy.hp - 10);
			profile.nextAction = m_tick + kRate;
			if (m_enemy.hp == 0)
			{
				profile.inventory["coin"] += 2;
				profile.xp += 30;
				m_enemy.readyAt = m_tick + m_enemy.respawnTicks;
				session.message = "The meadow slime dissolves. You earned two coins and 30 XP.";
				Stop(session);
			}
		}
	}

	void World::Tick()
	{
		++m_tick;
		for (auto& resource : m_resources)
		{
			if (resource.remaining == 0 && m_tick >= resource.readyAt) { resource.remaining = resource.capacity; resource.readyAt = 0; }
		}
		if (m_enemy.hp == 0 && m_tick >= m_enemy.readyAt) { m_enemy.hp = m_enemy.maxHp; m_enemy.readyAt = 0; m_enemy.nextAttack = m_tick; }
		for (auto& [peer, session] : m_sessions)
		{
			auto& profile = m_profiles.at(session.token);
			double budget = kStep;
			while (session.waypoint < session.path.size() && budget > 0)
			{
				const auto point = session.path[session.waypoint];
				const auto distance = Distance(profile.position, point);
				if (distance <= budget) { profile.position = point; budget -= distance; ++session.waypoint; }
				else { profile.position.x += (point.x - profile.position.x) / distance * budget; profile.position.z += (point.z - profile.position.z) / distance * budget; budget = 0; }
			}
			if (session.waypoint >= session.path.size())
			{
				if (session.action == "walking") { Stop(session); }
				else { Interact(profile, session); }
			}
		}
		if (m_enemy.hp > 0 && m_tick >= m_enemy.nextAttack)
		{
			for (auto& [peer, session] : m_sessions)
			{
				auto& profile = m_profiles.at(session.token);
				if (session.action == "attack" && Distance(profile.position, m_enemy.position) <= kReach)
				{
					profile.hp -= 8;
					m_enemy.nextAttack = m_tick + kRate;
					if (profile.hp <= 0) { profile.hp = 100; profile.position = m_spawn; session.message = "You wake in the village. Your belongings are safe."; Stop(session); }
					break;
				}
			}
		}
	}

	void World::Disconnect(PeerId peer) { m_sessions.erase(peer); }

	Json World::Snapshot(PeerId peer, double radius) const
	{
		const auto active = m_sessions.find(peer);
		if (active == m_sessions.end()) { return {}; }
		const auto& self = m_profiles.at(active->second.token);
		Json players = Json::array(), resources = Json::array(), enemies = Json::array();
		// Put self first; other actors never receive private progression fields.
		auto appendPlayer = [&](const Session& session, bool own)
		{
			const auto& profile = m_profiles.at(session.token);
			if (!own && Distance(self.position, profile.position) > radius) { return; }
			Json value{{"id", profile.id}, {"name", profile.name}, {"x", profile.position.x}, {"z", profile.position.z}, {"hp", profile.hp}, {"maxHp", 100}, {"action", session.action}};
			if (own)
			{
				value["xp"] = profile.xp;
				value["inventory"] = Json::array();
				for (const auto& [item, count] : profile.inventory) { if (count > 0) { value["inventory"].push_back({{"item", item}, {"count", count}}); } }
			}
			players.push_back(std::move(value));
		};
		appendPlayer(active->second, true);
		for (const auto& [id, session] : m_sessions) { if (id != peer) { appendPlayer(session, false); } }
		for (const auto& resource : m_resources)
		{
			if (Distance(self.position, resource.position) <= radius) { resources.push_back({{"id", resource.id}, {"available", resource.remaining > 0}, {"remaining", resource.remaining}}); }
		}
		if (Distance(self.position, m_enemy.position) <= radius) { enemies.push_back({{"id", m_enemy.id}, {"x", m_enemy.position.x}, {"z", m_enemy.position.z}, {"hp", m_enemy.hp}, {"maxHp", m_enemy.maxHp}, {"alive", m_enemy.hp > 0}}); }
		return {{"v", 1}, {"type", "state"}, {"tick", m_tick}, {"you", self.id}, {"players", players}, {"resources", resources}, {"enemies", enemies}, {"message", active->second.message}, {"questComplete", self.questComplete}};
	}
}
