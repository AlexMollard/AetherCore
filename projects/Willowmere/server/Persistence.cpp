#include "World.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <fstream>
#include <limits>
#include <set>
#include <stdexcept>
#include <system_error>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <bcrypt.h>
#else
#include <fcntl.h>
#include <sys/random.h>
#include <unistd.h>
#endif

namespace willowmere
{
	 namespace
	 {
		std::uint64_t Unsigned(const Json& object, const char* field, std::uint64_t maximum = std::numeric_limits<std::uint64_t>::max())
		{
			const auto& value = object.at(field);
			if (!value.is_number_integer() || (!value.is_number_unsigned() && value.get<std::int64_t>() < 0)) { throw std::runtime_error(std::string("Saved integer is invalid: ") + field); }
			const auto number = value.get<std::uint64_t>();
			if (number > maximum) { throw std::runtime_error(std::string("Saved integer exceeds range: ") + field); }
			return number;
		}
	 }
	std::string SecureToken()
	{
		std::array<unsigned char, 32> bytes{};
#ifdef _WIN32
		if (BCryptGenRandom(nullptr, bytes.data(), static_cast<ULONG>(bytes.size()), BCRYPT_USE_SYSTEM_PREFERRED_RNG) < 0) { throw std::runtime_error("OS credential generation failed"); }
#else
		std::size_t offset = 0;
		while (offset < bytes.size())
		{
			const auto count = getrandom(bytes.data() + offset, bytes.size() - offset, 0);
			if (count < 0 && errno == EINTR) { continue; }
			if (count <= 0) { throw std::runtime_error("OS credential generation failed"); }
			offset += static_cast<std::size_t>(count);
		}
#endif
		constexpr char kHex[] = "0123456789abcdef";
		std::string token;
		token.reserve(bytes.size() * 2);
		for (const auto byte : bytes) { token += kHex[byte >> 4]; token += kHex[byte & 15]; }
		return token;
	}

	void World::Save(const std::filesystem::path& dataDirectory) const
	{
		if (dataDirectory.empty()) { throw std::runtime_error("An explicit server data directory is required"); }
		const bool created = std::filesystem::create_directories(dataDirectory);
#ifndef _WIN32
		if (created) { std::filesystem::permissions(dataDirectory, std::filesystem::perms::owner_all); }
#else
		(void)created;
#endif
		Json profiles = Json::array(), resources = Json::array();
		for (const auto& [token, profile] : m_profiles)
		{
			profiles.push_back({{"token", token}, {"id", profile.id}, {"name", profile.name}, {"x", profile.position.x}, {"z", profile.position.z}, {"hp", profile.hp}, {"xp", profile.xp}, {"inventory", profile.inventory}, {"questComplete", profile.questComplete}, {"nextAction", profile.nextAction}});
		}
		for (const auto& resource : m_resources) { resources.push_back({{"id", resource.id}, {"remaining", resource.remaining}, {"readyAt", resource.readyAt}}); }
		const Json saved{{"version", 1}, {"tick", m_tick}, {"nextPlayer", m_next_id}, {"profiles", profiles}, {"resources", resources}, {"enemy", {{"hp", m_enemy.hp}, {"readyAt", m_enemy.readyAt}, {"nextAttack", m_enemy.nextAttack}}}};
		const auto temporary = dataDirectory / "world.json.tmp";
		const auto destination = dataDirectory / "world.json";
		{
			std::ofstream stream(temporary, std::ios::binary | std::ios::trunc);
			stream.exceptions(std::ios::badbit | std::ios::failbit);
			stream << saved.dump(2) << '\n';
			stream.flush();
			stream.close();
		}
#ifdef _WIN32
		if (!MoveFileExW(temporary.c_str(), destination.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) { throw std::system_error(static_cast<int>(GetLastError()), std::system_category(), "Atomic world replacement failed"); }
#else
		const int file = open(temporary.c_str(), O_RDONLY);
		if (file < 0) { throw std::system_error(errno, std::generic_category(), "Open world temporary"); }
		const int result = fsync(file);
		const int savedError = errno;
		close(file);
		if (result != 0) { throw std::system_error(savedError, std::generic_category(), "Flush world temporary"); }
		std::filesystem::rename(temporary, destination);
		const int directory = open(dataDirectory.c_str(), O_RDONLY | O_DIRECTORY);
		if (directory < 0) { throw std::system_error(errno, std::generic_category(), "Open data directory"); }
		const int directoryResult = fsync(directory);
		const int directoryError = errno;
		close(directory);
		if (directoryResult != 0) { throw std::system_error(directoryError, std::generic_category(), "Flush data directory"); }
#endif
	}

	void World::Load(const std::filesystem::path& dataDirectory)
	{
		if (!m_sessions.empty()) { throw std::runtime_error("Load must precede accepting players"); }
		const auto path = dataDirectory / "world.json";
		if (!std::filesystem::exists(path)) { return; }
		if (std::filesystem::file_size(path) > 32 * 1024 * 1024) { throw std::runtime_error("Saved world exceeds bounded size"); }
		std::ifstream stream(path, std::ios::binary);
		if (!stream) { throw std::runtime_error("Cannot read saved world"); }
		const auto saved = Json::parse(stream);
		if (Unsigned(saved, "version", 1) != 1 || !saved.at("profiles").is_array() || saved.at("profiles").size() > 10000) { throw std::runtime_error("Invalid saved world format"); }
		// Build and validate a replacement first so a partial/corrupt save cannot mutate the live world.
		World restored(m_definition, m_token_factory);
		restored.m_tick = Unsigned(saved, "tick", std::numeric_limits<std::uint64_t>::max() - 3600 * kRate);
		restored.m_next_id = Unsigned(saved, "nextPlayer", 1000000000);
		if (restored.m_next_id < 1000) { throw std::runtime_error("Invalid saved next player ID"); }
		std::set<std::uint64_t> ids;
		for (const auto& value : saved.at("profiles"))
		{
			const auto token = value.at("token").get<std::string>();
			Profile profile;
			profile.id = Unsigned(value, "id", restored.m_next_id - 1);
			profile.name = value.at("name");
			profile.position = {value.at("x"), value.at("z")};
			profile.hp = static_cast<int>(Unsigned(value, "hp", 100));
			profile.xp = static_cast<int>(Unsigned(value, "xp", std::numeric_limits<int>::max() - 100));
			if (!value.at("inventory").is_object()) { throw std::runtime_error("Invalid saved inventory object"); }
			for (auto item = value.at("inventory").begin(); item != value.at("inventory").end(); ++item)
			{
				profile.inventory.emplace(item.key(), static_cast<int>(Unsigned(value.at("inventory"), item.key().c_str(), std::numeric_limits<int>::max() - 100)));
			}
			profile.questComplete = value.at("questComplete");
			profile.nextAction = Unsigned(value, "nextAction", restored.m_tick + kRate);
			if (token.size() < 16 || token.size() > 128 || profile.id < 1000 || profile.id >= restored.m_next_id || !ids.insert(profile.id).second || !restored.IsWalkable(profile.position) || profile.hp < 1 || profile.hp > 100 || profile.xp < 0 || profile.name.empty() || profile.name.size() > 32)
			{
				throw std::runtime_error("Invalid saved profile");
			}
			for (const auto& [item, count] : profile.inventory)
			{
				if ((item != "log" && item != "ore" && item != "coin") || count < 0) { throw std::runtime_error("Invalid saved inventory"); }
			}
			if (!restored.m_profiles.emplace(token, std::move(profile)).second) { throw std::runtime_error("Duplicate saved credential"); }
		}
		if (saved.at("resources").size() != restored.m_resources.size()) { throw std::runtime_error("Saved resources do not match world"); }
		std::set<int> resourceIds;
		for (const auto& value : saved.at("resources"))
		{
			const auto id = static_cast<int>(Unsigned(value, "id", 1000000));
			auto resource = std::find_if(restored.m_resources.begin(), restored.m_resources.end(), [id](const Resource& entry) { return entry.id == id; });
			if (resource == restored.m_resources.end() || !resourceIds.insert(id).second) { throw std::runtime_error("Unknown saved resource"); }
			resource->remaining = static_cast<int>(Unsigned(value, "remaining", resource->capacity));
			resource->readyAt = Unsigned(value, "readyAt", restored.m_tick + resource->respawnTicks);
			if (resource->remaining < 0 || resource->remaining > resource->capacity) { throw std::runtime_error("Invalid saved resource capacity"); }
		}
		restored.m_enemy.hp = static_cast<int>(Unsigned(saved.at("enemy"), "hp", restored.m_enemy.maxHp));
		restored.m_enemy.readyAt = Unsigned(saved.at("enemy"), "readyAt", restored.m_tick + restored.m_enemy.respawnTicks);
		restored.m_enemy.nextAttack = Unsigned(saved.at("enemy"), "nextAttack", restored.m_tick + kRate);
		if (restored.m_enemy.hp < 0 || restored.m_enemy.hp > restored.m_enemy.maxHp) { throw std::runtime_error("Invalid saved enemy"); }
		*this = std::move(restored);
	}
}
