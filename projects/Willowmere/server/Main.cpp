#include "World.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <csignal>
#include <fstream>
#include <iostream>
#include <memory>
#include <thread>
#include <tuple>
#include <enet/enet.h>

namespace
{
	volatile std::sig_atomic_t g_stop = 0;
	void StopSignal(int) { g_stop = 1; }
	using Clock = std::chrono::steady_clock;
	struct Options
	{
		std::string bind = "127.0.0.1";
		std::uint16_t port = 27050;
		std::size_t maxPeers = 64;
		double radius = 32;
		double runSeconds = 0;
		std::filesystem::path world = WILLOWMERE_WORLD_FILE;
		std::filesystem::path data;
		std::filesystem::path stopFile;
	};
	Options Parse(int argc, char** argv)
	{
		Options options;
		for (int i = 1; i < argc; ++i)
		{
			const std::string argument = argv[i];
			if (argument == "--help")
			{
				std::cout << "WillowmereServer --data-dir <server-owned-directory> [--world world.json] [--bind 127.0.0.1] [--port 27050] [--max-peers 64] [--interest-radius 32] [--run-seconds N] [--stop-file private-path]\n";
				std::exit(0);
			}
			if (++i >= argc) { throw std::runtime_error("Missing value for " + argument); }
			const std::string value = argv[i];
			std::size_t used = 0;
			auto number = [&]() { auto parsed = std::stod(value, &used); if (used != value.size() || !std::isfinite(parsed)) { throw std::runtime_error("Invalid numeric option " + argument); } return parsed; };
			if (argument == "--bind") { options.bind = value; }
			else if (argument == "--data-dir") { options.data = value; }
			else if (argument == "--world") { options.world = value; }
			else if (argument == "--stop-file") { options.stopFile = value; }
			else if (argument == "--port") { auto parsed = number(); if (parsed < 1 || parsed > 65535 || std::floor(parsed) != parsed) { throw std::runtime_error("Port must be 1..65535"); } options.port = static_cast<std::uint16_t>(parsed); }
			else if (argument == "--max-peers") { auto parsed = number(); if (parsed < 1 || parsed > 128 || std::floor(parsed) != parsed) { throw std::runtime_error("Peer limit must be 1..128"); } options.maxPeers = static_cast<std::size_t>(parsed); }
			else if (argument == "--interest-radius") { options.radius = number(); if (options.radius < 2 || options.radius > 100) { throw std::runtime_error("Interest radius must be 2..100 metres"); } }
			else if (argument == "--run-seconds") { options.runSeconds = number(); if (options.runSeconds <= 0) { throw std::runtime_error("Run duration must be positive"); } }
			else { throw std::runtime_error("Unknown option " + argument); }
		}
		if (options.data.empty()) { throw std::runtime_error("--data-dir is required; use a private server-owned directory"); }
		return options;
	}
	bool Backlogged(const ENetPeer& peer)
	{
		std::size_t bytes = 0, count = 0;
		for (const auto* list : {&peer.outgoingCommands, &peer.outgoingSendReliableCommands, &peer.sentReliableCommands})
		{
			for (auto* entry = enet_list_begin(list); entry != enet_list_end(list); entry = enet_list_next(entry))
			{
				const auto* command = reinterpret_cast<const ENetOutgoingCommand*>(entry);
				bytes += command->fragmentLength + sizeof(ENetOutgoingCommand);
				if (++count > 256 || bytes > 256 * 1024) { return true; }
			}
		}
		return false;
	}
	bool Send(ENetPeer* peer, const std::string& bytes, bool reliable)
	{
		if (bytes.size() > 64 * 1024 || Backlogged(*peer)) { return false; }
		auto* packet = enet_packet_create(bytes.data(), bytes.size(), reliable ? ENET_PACKET_FLAG_RELIABLE : ENET_PACKET_FLAG_UNRELIABLE_FRAGMENT);
		if (!packet) { return false; }
		if (enet_peer_send(peer, reliable ? 0 : 1, packet) != 0) { enet_packet_destroy(packet); return false; }
		return true;
	}
	struct PeerState
	{
		willowmere::PeerId id = 0;
		Clock::time_point connected;
		unsigned received = 0;
		unsigned rejected = 0;
		bool joined = false;
	};
}

int main(int argc, char** argv)
{
	try
	{
		const auto options = Parse(argc, argv);
		std::ifstream definition(options.world);
		if (!definition) { throw std::runtime_error("Cannot open canonical world data"); }
		willowmere::World world(willowmere::Json::parse(definition));
		world.Load(options.data);
		world.Save(options.data); // Fail before accepting players if persistence is unavailable.
		if (enet_initialize() != 0) { throw std::runtime_error("ENet initialization failed"); }
		struct EnetLifetime { ~EnetLifetime() { enet_deinitialize(); } } enetLifetime;
		ENetAddress address{};
		if (enet_address_set_host(&address, options.bind.c_str()) != 0) { throw std::runtime_error("Invalid bind address"); }
		address.port = options.port;
		std::unique_ptr<ENetHost, decltype(&enet_host_destroy)> host(enet_host_create(&address, options.maxPeers, 3, 0, 0), enet_host_destroy);
		if (!host) { throw std::runtime_error("Cannot bind UDP server endpoint"); }
		// ENet applies this ceiling to outgoing snapshots as well as incoming packets.
		// Commands retain their stricter 2 KiB validation in World::Handle.
		host->maximumPacketSize = 64 * 1024;
		host->maximumWaitingData = 64 * 1024;
		std::signal(SIGINT, StopSignal);
		std::signal(SIGTERM, StopSignal);
		std::map<ENetPeer*, PeerState> peers;
		std::uint64_t nextPeer = 1, received = 0, rejected = 0, peakPlayers = 0, snapshots = 0;
		double maximumTickUs = 0, totalTickUs = 0;
		std::uint64_t simulationTicks = 0;
		const auto started = Clock::now();
		auto nextTick = started;
		bool savePending = false;
		std::vector<std::tuple<ENetPeer*, willowmere::PeerId, std::string>> welcomes;
		auto drop = [&](ENetPeer* peer)
		{
			auto found = peers.find(peer);
			if (found != peers.end()) { world.Disconnect(found->second.id); peers.erase(found); savePending = true; }
			enet_peer_disconnect_now(peer, 1);
		};
		std::cout << "Willowmere listening on " << options.bind << ':' << options.port << " at 20Hz; peer limit " << options.maxPeers << "; data " << std::filesystem::absolute(options.data).string() << std::endl;
		while (!g_stop && (options.stopFile.empty() || !std::filesystem::exists(options.stopFile)) && (options.runSeconds == 0 || std::chrono::duration<double>(Clock::now() - started).count() < options.runSeconds))
		{
			const auto pollStart = Clock::now();
			ENetEvent event{};
			for (int work = 0; work < 256 && Clock::now() - pollStart < std::chrono::milliseconds(2) && enet_host_service(host.get(), &event, 0) > 0; ++work)
			{
				if (event.type == ENET_EVENT_TYPE_CONNECT)
				{
					peers.emplace(event.peer, PeerState{nextPeer++, Clock::now()});
					enet_peer_timeout(event.peer, 8, 3000, 10000);
				}
				else if (event.type == ENET_EVENT_TYPE_DISCONNECT) { drop(event.peer); }
				else if (event.type == ENET_EVENT_TYPE_RECEIVE)
				{
					std::unique_ptr<ENetPacket, decltype(&enet_packet_destroy)> packet(event.packet, enet_packet_destroy);
					auto found = peers.find(event.peer);
					if (found == peers.end()) { continue; }
					++received;
					if (++found->second.received > 8) { ++rejected; drop(event.peer); continue; }
					const auto reply = world.Handle(found->second.id, std::string_view(reinterpret_cast<const char*>(packet->data), packet->dataLength));
					if (!reply.accepted)
					{
						++rejected;
						if ((reply.violation && ++found->second.rejected > 8) || !Send(event.peer, willowmere::Json{{"v", 1}, {"type", "error"}, {"message", reply.error}}.dump(), true)) { drop(event.peer); }
					}
					else if (!reply.packet.empty())
					{
						found->second.joined = true;
						welcomes.emplace_back(event.peer, found->second.id, reply.packet.dump());
						savePending = true;
					}
				}
			}
			if (Clock::now() >= nextTick)
			{
				const auto tickStart = Clock::now();
				world.Tick();
				++simulationTicks;
				peakPlayers = std::max(peakPlayers, static_cast<std::uint64_t>(world.PlayerCount()));
				if (savePending || world.TickCount() % 100 == 0) { world.Save(options.data); savePending = false; }
				// Reconnect credentials are durable before clients receive their welcome.
				for (const auto& [peer, generation, bytes] : welcomes)
				{
					const auto current = peers.find(peer);
					// ENet reuses peer slots. A queued credential belongs to the connection
					// generation that joined, never to a later occupant of the same pointer.
					if (current != peers.end() && current->second.id == generation && !Send(peer, bytes, true)) { drop(peer); }
				}
				welcomes.clear();
				std::vector<ENetPeer*> stale;
				for (auto& [peer, state] : peers)
				{
					state.received = 0;
					if ((!state.joined && Clock::now() - state.connected > std::chrono::seconds(5)) || Backlogged(*peer)) { stale.push_back(peer); continue; }
					if (state.joined && !Send(peer, world.Snapshot(state.id, options.radius).dump(), false)) { stale.push_back(peer); }
					else if (state.joined) { ++snapshots; }
				}
				for (auto* peer : stale) { drop(peer); }
				enet_host_flush(host.get());
				const double elapsed = std::chrono::duration<double, std::micro>(Clock::now() - tickStart).count();
				totalTickUs += elapsed;
				maximumTickUs = std::max(maximumTickUs, elapsed);
				nextTick += std::chrono::milliseconds(50);
				// Bound catch-up to one tick after an operating-system stall; never spin indefinitely.
				if (nextTick + std::chrono::milliseconds(250) < Clock::now()) { nextTick = Clock::now(); }
			}
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		}
		world.Save(options.data);
		std::cout << willowmere::Json{{"type", "serverReport"}, {"ticks", simulationTicks}, {"worldTick", world.TickCount()}, {"peakPlayers", peakPlayers}, {"received", received}, {"rejected", rejected}, {"snapshots", snapshots}, {"meanTickUs", simulationTicks ? totalTickUs / simulationTicks : 0}, {"maxTickUs", maximumTickUs}}.dump() << std::endl;
		return 0;
	}
	catch (const std::exception& error)
	{
		std::cerr << "Willowmere fatal: " << error.what() << '\n';
		return 1;
	}
}
