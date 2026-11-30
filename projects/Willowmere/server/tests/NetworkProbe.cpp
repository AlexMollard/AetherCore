#include "World.hpp"

#include <algorithm>
#include <chrono>
#include <fstream>
#include <iostream>
#include <memory>
#include <limits>
#include <thread>
#include <enet/enet.h>

using willowmere::Json;
namespace
{
	struct Client
	{
		ENetPeer* peer = nullptr;
		bool welcomed = false;
		std::string resume;
		std::uint64_t id = 0, sequence = 0, firstTick = 0, lastTick = 0, snapshots = 0;
		Json state;
	};
	void Send(Client& client, Json packet)
	{
		packet["v"] = 1;
		if (packet["type"] != "hello") { packet["seq"] = ++client.sequence; }
		const auto bytes = packet.dump();
		auto* wire = enet_packet_create(bytes.data(), bytes.size(), ENET_PACKET_FLAG_RELIABLE);
		if (!wire || enet_peer_send(client.peer, 0, wire) != 0) { if (wire) { enet_packet_destroy(wire); } throw std::runtime_error("Probe send failed"); }
	}
	int Count(const Json& state, const std::string& item)
	{
		if (!state.contains("players")) { return 0; }
		for (const auto& player : state["players"])
		{
			if (player["id"] == state["you"])
			{
				for (const auto& entry : player["inventory"]) { if (entry["item"] == item) { return entry["count"]; } }
			}
		}
		return 0;
	}
}

int main(int argc, char** argv)
{
	try
	{
		std::string hostName = "127.0.0.1", resumePath;
		int port = 27050, count = 2, seconds = 5;
		bool exercise = false, flood = false;
		for (int i = 1; i < argc; ++i)
		{
			const std::string argument = argv[i];
			if (argument == "--exercise") { exercise = true; continue; }
			if (argument == "--flood") { flood = true; continue; }
			if (++i >= argc) { throw std::runtime_error("Missing probe option value"); }
			if (argument == "--host") { hostName = argv[i]; }
			else if (argument == "--port") { port = std::stoi(argv[i]); }
			else if (argument == "--clients") { count = std::stoi(argv[i]); }
			else if (argument == "--seconds") { seconds = std::stoi(argv[i]); }
			else if (argument == "--resume-file") { resumePath = argv[i]; }
			else { throw std::runtime_error("Unknown probe option"); }
		}
		if (count < 1 || count > 128 || port < 1 || port > 65535 || seconds < 1 || seconds > 3600) { throw std::runtime_error("Probe option out of range"); }
		Json credentials = Json::array();
		if (!resumePath.empty() && std::filesystem::exists(resumePath)) { std::ifstream file(resumePath); file >> credentials; }
		if (enet_initialize() != 0) { throw std::runtime_error("ENet initialize failed"); }
		struct EnetLifetime { ~EnetLifetime() { enet_deinitialize(); } } lifetime;
		std::unique_ptr<ENetHost, decltype(&enet_host_destroy)> host(enet_host_create(nullptr, count, 3, 0, 0), enet_host_destroy);
		if (!host) { throw std::runtime_error("Client host create failed"); }
		host->maximumWaitingData = 4 * 1024 * 1024;
		host->maximumPacketSize = 64 * 1024;
		// A load probe multiplexes many clients through one socket; size its receive
		// buffer for a complete snapshot burst rather than a single client's traffic.
		enet_socket_set_option(host->socket, ENET_SOCKOPT_RCVBUF, 4 * 1024 * 1024);
		ENetAddress address{};
		if (enet_address_set_host(&address, hostName.c_str()) != 0) { throw std::runtime_error("Cannot resolve server"); }
		address.port = static_cast<enet_uint16>(port);
		std::vector<Client> clients(count);
		std::map<ENetPeer*, int> indexes;
		for (int i = 0; i < count; ++i)
		{
			clients[i].peer = enet_host_connect(host.get(), &address, 3, 0);
			if (!clients[i].peer) { throw std::runtime_error("Client connect allocation failed"); }
			if (i < credentials.size()) { clients[i].resume = credentials[i]; }
			indexes.emplace(clients[i].peer, i);
		}
		using Clock = std::chrono::steady_clock;
		const auto start = Clock::now();
		auto nextMove = start;
		int stage = 0;
		bool sharedResource = false, sharedEnemy = false, floodSent = false, floodDisconnected = false;
		std::uint64_t bytesReceived = 0;
		std::size_t peakVisible = 0;
		while (Clock::now() - start < std::chrono::seconds(seconds))
		{
			ENetEvent event{};
			for (int work = 0; work < 1024 && enet_host_service(host.get(), &event, 0) > 0; ++work)
			{
				auto& client = clients.at(indexes.at(event.peer));
				if (event.type == ENET_EVENT_TYPE_CONNECT) { Send(client, {{"type", "hello"}, {"name", "Probe " + std::to_string(indexes.at(event.peer))}, {"resume", client.resume}}); }
				else if (event.type == ENET_EVENT_TYPE_DISCONNECT)
				{
					if (flood && indexes.at(event.peer) == count - 1) { floodDisconnected = true; }
					else { throw std::runtime_error("Healthy probe client disconnected"); }
				}
				else if (event.type == ENET_EVENT_TYPE_RECEIVE)
				{
					std::unique_ptr<ENetPacket, decltype(&enet_packet_destroy)> packet(event.packet, enet_packet_destroy);
					bytesReceived += packet->dataLength;
					const auto value = Json::parse(packet->data, packet->data + packet->dataLength);
					if (value.at("type") == "welcome")
					{
						if (client.welcomed) { throw std::runtime_error("Connection received duplicate/cross-generation welcome"); }
						client.welcomed = true; client.id = value.at("player"); client.resume = value.at("resume");
					}
					else if (value.at("type") == "state")
					{
						if (client.welcomed && value.at("you") != client.id) { throw std::runtime_error("Snapshot identity differs from this connection's welcome"); }
						if (client.snapshots == 0) { client.firstTick = value.at("tick"); }
						client.lastTick = value.at("tick");
						++client.snapshots;
						client.state = value;
						peakVisible = std::max(peakVisible, value.at("players").size());
						for (const auto& player : value.at("players"))
						{
							if (player.at("id") != value.at("you") && (player.contains("inventory") || player.contains("xp"))) { throw std::runtime_error("Server leaked private progression"); }
						}
						if (indexes.at(event.peer) != 0)
						{
							for (const auto& resource : value.at("resources")) { if (resource.at("id") == 1 && resource.at("remaining") == 0) { sharedResource = true; } }
							for (const auto& enemy : value.at("enemies")) { if (enemy.at("alive") == false) { sharedEnemy = true; } }
						}
					}
					else if (value.at("type") == "error" && !flood) { throw std::runtime_error("Server rejected healthy probe: " + value.at("message").get<std::string>()); }
				}
			}
			if (exercise && clients[0].welcomed)
			{
				auto& actor = clients[0];
				if (stage == 0) { Send(actor, {{"type", "gather"}, {"target", 1}}); stage = 1; }
				else if (stage == 1 && Count(actor.state, "log") >= 5) { Send(actor, {{"type", "talk"}, {"target", 101}}); stage = 2; }
				else if (stage == 2 && actor.state.value("questComplete", false)) { Send(actor, {{"type", "attack"}, {"target", 201}}); stage = 3; }
				else if (stage == 3 && Count(actor.state, "coin") >= 7) { stage = 4; }
			}
			if (!exercise && Clock::now() >= nextMove)
			{
				for (int i = 0; i < count; ++i) { if (clients[i].welcomed && !(flood && i == count - 1)) { Send(clients[i], {{"type", "move"}, {"x", .5 + i % 4}, {"z", .5 + i / 4 % 4}}); } }
				nextMove = Clock::now() + std::chrono::milliseconds(500);
			}
			if (flood && !floodSent && clients.back().welcomed)
			{
				for (int i = 0; i < 200; ++i) { Send(clients.back(), {{"type", "stop"}}); }
				floodSent = true;
			}
			enet_host_flush(host.get());
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		}
		std::uint64_t totalSnapshots = 0, minTickSpan = std::numeric_limits<std::uint64_t>::max();
		credentials = Json::array();
		for (int i = 0; i < count; ++i)
		{
			auto& client = clients[i];
			if (!client.welcomed) { throw std::runtime_error("Not all clients received welcome"); }
			if (!(flood && i == count - 1))
			{
				if (client.snapshots < 2 || client.lastTick <= client.firstTick || client.lastTick - client.firstTick < static_cast<std::uint64_t>(std::max(1, seconds - 2) * 20)) { throw std::runtime_error("Healthy client's simulation did not progress for requested duration: player=" + std::to_string(client.id) + " firstTick=" + std::to_string(client.firstTick) + " lastTick=" + std::to_string(client.lastTick) + " snapshots=" + std::to_string(client.snapshots)); }
				minTickSpan = std::min(minTickSpan, client.lastTick - client.firstTick);
			}
			totalSnapshots += client.snapshots;
			credentials.push_back(client.resume);
			enet_peer_disconnect(client.peer, 0);
		}
		enet_host_flush(host.get());
		if (!resumePath.empty()) { std::ofstream file(resumePath); file.exceptions(std::ios::badbit | std::ios::failbit); file << credentials.dump(2); }
		if (exercise && (stage != 4 || (count > 1 && (!sharedResource || !sharedEnemy)))) { throw std::runtime_error("Gameplay/shared-state exercise incomplete; use a fresh server data directory and --seconds 25"); }
		if (flood && !floodDisconnected) { throw std::runtime_error("Flooding client was not disconnected"); }
		std::cout << Json{{"type", "probeReport"}, {"clients", count}, {"seconds", seconds}, {"snapshots", totalSnapshots}, {"bytesReceived", bytesReceived}, {"minimumTickSpan", minTickSpan}, {"peakVisible", peakVisible}, {"gameplayStage", stage}, {"sharedResource", sharedResource}, {"sharedEnemy", sharedEnemy}, {"floodDisconnected", floodDisconnected}, {"firstPlayer", clients[0].id}, {"firstPlayerCoins", Count(clients[0].state, "coin")}, {"firstPlayerQuest", clients[0].state.value("questComplete", false)}, {"passed", true}}.dump() << '\n';
		return 0;
	}
	catch (const std::exception& error) { std::cerr << "Probe failed: " << error.what() << '\n'; return 1; }
}
