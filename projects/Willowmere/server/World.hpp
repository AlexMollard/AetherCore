#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <vector>
#include <nlohmann/json.hpp>

namespace willowmere
{
	using Json = nlohmann::json;
	using PeerId = std::uint64_t;
	struct Point { double x = 0; double z = 0; };
	struct Reply
	{
		bool accepted = false;
		std::string error;
		Json packet;
		bool violation = true;
	};

	// Single-threaded deterministic world; no renderer, window, ECS or scripting dependency.
	class World
	{
	public:
		using TokenFactory = std::function<std::string()>;
		explicit World(Json definition, TokenFactory tokenFactory = {});
		Reply Handle(PeerId peer, std::string_view bytes);
		void Disconnect(PeerId peer);
		void Tick();
		Json Snapshot(PeerId peer, double radius = 32) const;
		void Save(const std::filesystem::path& dataDirectory) const;
		void Load(const std::filesystem::path& dataDirectory);
		bool IsWalkable(Point point) const;
		std::size_t PlayerCount() const { return m_sessions.size(); }
		std::uint64_t TickCount() const { return m_tick; }
		static constexpr std::size_t kMaxCommandBytes = 2048;
		static constexpr std::uint64_t kRate = 20;

	private:
		struct Profile
		{
			std::uint64_t id = 0;
			std::string name;
			Point position;
			int hp = 100;
			int xp = 0;
			std::map<std::string, int> inventory;
			bool questComplete = false;
			std::uint64_t nextAction = 0;
		};
		struct Session
		{
			std::string token;
			std::uint64_t sequence = 0;
			std::uint64_t window = 0;
			unsigned commands = 0;
			std::string action = "idle";
			std::string message = "Welcome to Willowmere. Ask Guide Elowen about helping the village.";
			int target = 0;
			std::vector<Point> path;
			std::size_t waypoint = 0;
		};
		struct Resource
		{
			int id = 0;
			std::string kind;
			Point position;
			int capacity = 0;
			int remaining = 0;
			std::uint64_t respawnTicks = 0;
			std::uint64_t readyAt = 0;
		};
		struct Enemy
		{
			int id = 201;
			Point position;
			int hp = 30;
			int maxHp = 30;
			std::uint64_t respawnTicks = 300;
			std::uint64_t readyAt = 0;
			std::uint64_t nextAttack = 0;
		};
		Reply Hello(PeerId peer, const Json& packet);
		std::vector<Point> FindPath(Point from, Point to, double reach) const;
		void Interact(Profile& profile, Session& session);
		void Stop(Session& session);
		Json m_definition;
		TokenFactory m_token_factory;
		std::map<std::string, Profile> m_profiles;
		std::map<PeerId, Session> m_sessions;
		std::vector<Resource> m_resources;
		Enemy m_enemy;
		Point m_spawn;
		Point m_guide;
		int m_guide_id = 101;
		std::uint64_t m_tick = 0;
		std::uint64_t m_next_id = 1000;
	};
}
