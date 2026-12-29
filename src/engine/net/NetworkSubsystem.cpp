#include "net/NetworkSubsystem.hpp"

#include <cstring>
#include <chrono>

#include <enet/enet.h>

#include "net/EnetInit.hpp"
#include "utils/Logger.hpp"

namespace aether::net
{
	namespace
	{
		// The flag for a non-reliable send. ENet's default (no flags) is already
		// unreliable-SEQUENCED: the receiving channel drops a packet whose sequence
		// number is older than one it has already delivered, which is exactly what
		// kChannelSnapshot is documented to give (NetTypes.hpp). UNRELIABLE_FRAGMENT
		// adds the one thing the default lacks - a payload over the MTU is fragmented
		// unreliably instead of being silently promoted to a reliable, retransmitted,
		// head-of-line-blocking transfer. A snapshot carries ~12 bytes per changed
		// field across the whole relevant set, so exceeding the MTU is routine.
		//
		// ENET_PACKET_FLAG_UNSEQUENCED would be WRONG here and is a different flag
		// entirely: it bypasses the channel's sequence check, so a reordered snapshot
		// is delivered and applied. Combined with per-field change detection that
		// never resends an unchanged value, a stale field applied out of order stays
		// wrong until that field next changes - permanently, in the common case.
		constexpr enet_uint32 kUnreliableSequenced = ENET_PACKET_FLAG_UNRELIABLE_FRAGMENT;

		// ENet bounds a peer's buffered incoming data at 32 MB (host->maximumWaitingData),
		// not at the count delivered per service call - so a flooding peer can hand one
		// Poll a batch that all gets copied onto the main thread before any upper layer
		// sees a byte. No legitimate message comes close to this (a fragmented snapshot
		// is ~8 KB), so anything larger is dropped here rather than copied.
		constexpr std::size_t kMaxPacketBytes = 64 * 1024;
	} // namespace

	NetworkSubsystem::~NetworkSubsystem()
	{
		Disconnect();
	}

	bool NetworkSubsystem::Host(std::uint16_t port, int maxPeers)
	{
		Disconnect();
		if (!AcquireEnet())
		{
			m_lastError = "enet_initialize failed";
			return false;
		}
		m_enetAcquired = true;

		ENetAddress address{};
		address.host = ENET_HOST_ANY;
		address.port = port;
		m_host = enet_host_create(&address, static_cast<std::size_t>(maxPeers), kChannelCount, 0, 0);
		if (m_host == nullptr)
		{
			m_lastError = "enet_host_create failed (port in use?)";
			ReleaseEnet();
			m_enetAcquired = false;
			return false;
		}
		m_host->maximumWaitingData = kMaxPeerWaitingBytes;
		m_host->maximumPacketSize = kMaxPacketBytes;
		m_traversal = std::make_unique<NatTraversal>(m_host);
		m_role = NetRole::Host;
		m_localId = kInvalidConnection;
		m_nextPeerId = 1;
		AE_INFO(LogCategory::App, "Hosting on port {}", port);
		return true;
	}

	bool NetworkSubsystem::Connect(std::string_view host, std::uint16_t port)
	{
		Disconnect();
		if (!AcquireEnet())
		{
			m_lastError = "enet_initialize failed";
			return false;
		}
		m_enetAcquired = true;

		m_host = enet_host_create(nullptr, 1, kChannelCount, 0, 0);
		if (m_host == nullptr)
		{
			m_lastError = "enet_host_create failed";
			ReleaseEnet();
			m_enetAcquired = false;
			return false;
		}

		ENetAddress address{};
		const std::string hostStr{host};
		m_host->maximumWaitingData = kMaxPeerWaitingBytes;
		m_host->maximumPacketSize = kMaxPacketBytes;
		if (enet_address_set_host(&address, hostStr.c_str()) != 0)
		{
			m_lastError = "could not resolve '" + hostStr + "'";
			enet_host_destroy(m_host);
			m_host = nullptr;
			ReleaseEnet();
			m_enetAcquired = false;
			return false;
		}
		address.port = port;

		m_serverPeer = enet_host_connect(m_host, &address, kChannelCount, 0);
		if (m_serverPeer == nullptr)
		{
			m_lastError = "no available peers";
			enet_host_destroy(m_host);
			m_host = nullptr;
			ReleaseEnet();
			m_enetAcquired = false;
			return false;
		}
		m_traversal = std::make_unique<NatTraversal>(m_host);
		m_role = NetRole::Client;
		return true;
	}

	std::uint16_t NetworkSubsystem::BoundPort() const
	{
		// ENetHost::address keeps the port that was asked for on some platforms.
		ENetAddress bound{};
		return m_host != nullptr && enet_socket_get_address(m_host->socket, &bound) == 0 ? bound.port : std::uint16_t{0};
	}

	bool NetworkSubsystem::ConnectThrough(const NatTraversal::Endpoint& peer)
	{
		if (m_host == nullptr)
		{
			m_lastError = "no socket to connect through - call Host() before punching";
			return false;
		}
		if (m_serverPeer != nullptr)
		{
			m_lastError = "already connected to a host";
			return false;
		}

		// Endpoint and ENetAddress share a convention exactly - host in network order,
		// port in host order - so this is a copy rather than a conversion.
		ENetAddress address{};
		address.host = peer.host;
		address.port = peer.port;

		m_serverPeer = enet_host_connect(m_host, &address, kChannelCount, 0);
		if (m_serverPeer == nullptr)
		{
			m_lastError = "no available peers";
			return false;
		}
		// Nothing is destroyed and nothing is rebound: the traversal, its intercept and
		// the socket all survive, which is the point.
		m_role = NetRole::Client;
		m_localId = kInvalidConnection;
		return true;
	}

	void NetworkSubsystem::Disconnect()
	{
		// Before the host, always: its destructor clears the intercept it installed, and
		// a callback left pointing at freed state fires on the next datagram.
		m_traversal.reset();
		if (m_host != nullptr)
		{
			if (m_serverPeer != nullptr)
			{
				enet_peer_disconnect_now(m_serverPeer, 0);
				m_serverPeer = nullptr;
			}
			// A HOST DELIBERATELY DOES NOT DISCONNECT ITS PEERS HERE, and that is not an
			// omission. ENet's disconnect handler begins with enet_peer_reset_queues,
			// which throws away every packet the receiver has taken off the wire but not
			// yet dispatched - so a disconnect sent microseconds behind a message (which
			// is what "broadcast a goodbye, then shut down" means) arrives in the same
			// service call at the far end and destroys the goodbye before the
			// application ever sees it. The message a host quits with matters more than
			// the handshake: a client that receives it tears its own session down at
			// once, which is prompter than being disconnected. One that misses it falls
			// back to the transport timeout, which is exactly what a crashed host looks
			// like - and is what it should be treated as.
			//
			// A host dropping ONE peer is a different case and does disconnect it: see
			// DisconnectPeer, which can defer the drop because the host stays alive to
			// finish sending first.
			enet_host_destroy(m_host);
			m_host = nullptr;
		}
		if (m_enetAcquired)
		{
			ReleaseEnet();
			m_enetAcquired = false;
		}
		m_role = NetRole::Offline;
		m_localId = kInvalidConnection;
		m_events.reset();
	}

	void NetworkSubsystem::DisconnectPeer(ConnectionId peer)
	{
		if (m_host == nullptr || m_role != NetRole::Host)
		{
			return;
		}
		if (ENetPeer* target = PeerFor(peer))
		{
			enet_peer_disconnect_later(target, 0);
		}
	}

	void NetworkSubsystem::Flush()
	{
		if (m_host != nullptr)
		{
			enet_host_flush(m_host);
		}
	}

	_ENetPeer* NetworkSubsystem::PeerFor(ConnectionId id) const
	{
		if (m_host == nullptr)
		{
			return nullptr;
		}
		for (std::size_t i = 0; i < m_host->peerCount; ++i)
		{
			ENetPeer* peer = &m_host->peers[i];
			if (peer->state == ENET_PEER_STATE_CONNECTED && static_cast<ConnectionId>(reinterpret_cast<std::uintptr_t>(peer->data)) == id)
			{
				return peer;
			}
		}
		return nullptr;
	}

	std::uint32_t NetworkSubsystem::RoundTripMs(ConnectionId peer) const
	{
		if (m_host == nullptr)
		{
			return 0;
		}
		const ENetPeer* target = m_role == NetRole::Client ? m_serverPeer : PeerFor(peer);
		if (target == nullptr || target->state != ENET_PEER_STATE_CONNECTED)
		{
			return 0;
		}
		return static_cast<std::uint32_t>(target->roundTripTime);
	}

	std::size_t NetworkSubsystem::QueuedSendBytes(ConnectionId peer) const
	{
		const ENetPeer* target = m_role == NetRole::Client ? m_serverPeer : PeerFor(peer);
		if (target == nullptr)
		{
			return 0;
		}
		std::size_t bytes = 0;
		for (const ENetList* commands : {&target->sentReliableCommands, &target->outgoingSendReliableCommands, &target->outgoingCommands})
		{
			for (const ENetListNode* node = commands->sentinel.next; node != &commands->sentinel; node = node->next)
			{
				const auto* command = reinterpret_cast<const ENetOutgoingCommand*>(node);
				bytes += command->fragmentLength + sizeof(ENetProtocol);
			}
		}
		return bytes;
	}

	void NetworkSubsystem::Send(ConnectionId peer, int channel, bool reliable, std::span<const std::byte> bytes)
	{
		if (m_host == nullptr || bytes.empty() || channel < 0 || channel >= kChannelCount)
		{
			return;
		}
		ENetPeer* target = m_role == NetRole::Client ? m_serverPeer : PeerFor(peer);
		if (target == nullptr)
		{
			return;
		}
		ENetPacket* packet = enet_packet_create(bytes.data(), bytes.size(),
		        reliable ? ENET_PACKET_FLAG_RELIABLE : kUnreliableSequenced);
		// enet_packet_create returns nullptr on allocation failure, and both
		// enet_peer_send and enet_host_broadcast dereference the packet - returning
		// here is the only path that does not crash inside ENet.
		if (packet == nullptr)
		{
			return;
		}
		// enet_peer_send only takes ownership of the packet on success; on failure
		// (bad channel, oversized payload, allocation failure) it leaves the packet
		// with a zero refcount for us to free, or it leaks.
		if (enet_peer_send(target, static_cast<enet_uint8>(channel), packet) != 0)
		{
			enet_packet_destroy(packet);
		}
	}

	void NetworkSubsystem::Broadcast(int channel, bool reliable, std::span<const std::byte> bytes)
	{
		if (m_host == nullptr || bytes.empty() || channel < 0 || channel >= kChannelCount)
		{
			return;
		}
		ENetPacket* packet = enet_packet_create(bytes.data(), bytes.size(),
		        reliable ? ENET_PACKET_FLAG_RELIABLE : kUnreliableSequenced);
		if (packet == nullptr)
		{
			return; // allocation failure; enet_host_broadcast would dereference null
		}
		// enet_host_broadcast frees the packet itself when no peer accepts it, unlike
		// enet_peer_send - do not destroy it here.
		enet_host_broadcast(m_host, static_cast<enet_uint8>(channel), packet);
	}

	void NetworkSubsystem::Poll()
	{
		m_events = std::make_shared<std::vector<NetEvent>>();
		if (m_host == nullptr)
		{
			return;
		}

		ENetEvent event{};
		std::size_t serviced = 0;
		std::size_t bytes = 0;
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(2);
		// Reserve room for the largest accepted packet before consuming an event.
		// Remaining reliable events stay in ENet in their original order. The time
		// budget is cooperative: one ENet service call can finish past the deadline.
		while (serviced < kMaxPollEvents && bytes + kMaxPacketBytes <= kMaxPollBytes &&
			std::chrono::steady_clock::now() < deadline && enet_host_service(m_host, &event, 0) > 0)
		{
			++serviced;
			switch (event.type)
			{
			case ENET_EVENT_TYPE_NONE:
				break;
			case ENET_EVENT_TYPE_CONNECT:
			{
				// The host stamps each peer with a small stable id; the client's single
				// peer is the server and never needs one.
				const ConnectionId id = m_role == NetRole::Host ? m_nextPeerId++ : kInvalidConnection;
				event.peer->data = reinterpret_cast<void*>(static_cast<std::uintptr_t>(id));
				m_events->push_back(NetEvent{.kind = NetEvent::Kind::Connected, .peer = id});
				break;
			}
			case ENET_EVENT_TYPE_DISCONNECT:
			{
				// If this was the client's link to the host, forget it here or the
				// transport stays wedged: m_serverPeer dangling makes Role() report
				// Client over a dead link and ConnectThrough refuse with "already
				// connected to a host" - and Connect() would destroy the socket and
				// the NAT mapping the punch that led here created.
				if (event.peer == m_serverPeer)
				{
					m_serverPeer = nullptr;
				}
				const auto id = static_cast<ConnectionId>(reinterpret_cast<std::uintptr_t>(event.peer->data));
				event.peer->data = nullptr;
				m_events->push_back(NetEvent{.kind = NetEvent::Kind::Disconnected, .peer = id});
				break;
			}
			case ENET_EVENT_TYPE_RECEIVE:
			{
				// The packet is always destroyed - ENet's budget must keep draining or
				// the peer stalls - but only packets under the ceiling are copied into
				// m_events. See kMaxPacketBytes above.
				if (event.packet->dataLength <= kMaxPacketBytes)
				{
					bytes += event.packet->dataLength;
					const auto id = static_cast<ConnectionId>(reinterpret_cast<std::uintptr_t>(event.peer->data));
					NetEvent e{.kind = NetEvent::Kind::Data, .peer = id, .channel = event.channelID};
					e.data.resize(event.packet->dataLength);
					std::memcpy(e.data.data(), event.packet->data, event.packet->dataLength);
					m_events->push_back(std::move(e));
				}
				enet_packet_destroy(event.packet);
				break;
			}
			default:
				break;
			}
		}
	}
} // namespace aether::net
