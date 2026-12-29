#pragma once

#include <span>
#include <string>
#include <string_view>
#include <vector>
#include <unordered_set>

#include <memory>
#include <utility>

#include "net/NatTraversal.hpp"
#include "net/NetTypes.hpp"

struct _ENetHost;
struct _ENetPeer;

namespace aether::net
{
	struct WebSocketState;
	// ENet transport. Deliberately knows nothing about entities, components or
	// replication - it moves bytes between peers and reports connection events.
	// The replication layer in src/app/net sits on top of this.
	//
	// Polled on the MAIN thread from the network systems, not on a worker: unlike
	// the editor's ControlServer (which hands work across a queue and touches
	// nothing live), replication reads and writes the ECS every tick.
	class NetworkSubsystem
	{
	public:
		NetworkSubsystem() = default;
		~NetworkSubsystem();

		NetworkSubsystem(const NetworkSubsystem&) = delete;
		NetworkSubsystem& operator=(const NetworkSubsystem&) = delete;

		bool Host(std::uint16_t port, int maxPeers);
		bool Connect(std::string_view host, std::uint16_t port);
#ifdef __EMSCRIPTEN__
		// Configure before Host/Connect. The gateway enforces its own origin, token,
		// room and native-target policy; the browser never opens a native socket.
		void ConfigureWebGateway(std::string_view url, std::string_view token, std::string_view room = {}, std::string_view targetAlias = {});
		void SetWebGatewayRoom(std::string_view room);
		[[nodiscard]] bool WebGatewayOpen() const;
#endif

		// Connects to a peer over the socket this transport ALREADY owns, rather than
		// binding a new one.
		//
		// This is the only way to connect after a punch, and the distinction is the
		// whole reason it exists. Connect() above starts by tearing the transport down
		// and binding a fresh socket - which discards the NAT mapping the punch just
		// created, because a mapping belongs to the socket that made it. The peer would
		// then be sending to a hole nothing is listening behind.
		//
		// So a player who intends to traverse calls Host() first (binding a known port),
		// punches, and connects with this. Their role becomes Client; the socket does not
		// change, and neither does the hole.
		bool ConnectThrough(const NatTraversal::Endpoint& peer);

#ifndef __EMSCRIPTEN__
		// The port the socket really has, which matters when 0 was asked for: the one a
		// peer must be told. 0 with no socket.
		[[nodiscard]] std::uint16_t BoundPort() const;
#endif

		void Disconnect();

		// Drops ONE peer (host only), after everything already queued for it has been
		// sent. `enet_peer_disconnect_later` rather than `_now` is the whole point: the
		// caller's last word to that peer - the reason it is being dropped - is a
		// reliable packet sitting in the outgoing queue, and `_now` would tear the link
		// down on top of it.
		void DisconnectPeer(ConnectionId peer);

		// Pushes everything queued onto the wire immediately instead of waiting for the
		// next Poll. Needed exactly once: a peer that is about to destroy its host has
		// no next Poll, so a goodbye broadcast would never leave the process.
		void Flush();

		void Send(ConnectionId peer, int channel, bool reliable, std::span<const std::byte> bytes);
		// Payload and command bytes queued locally, including unacknowledged reliable fragments.
		[[nodiscard]] std::size_t QueuedSendBytes(ConnectionId peer) const;
		void Broadcast(int channel, bool reliable, std::span<const std::byte> bytes);

		// Publishes a bounded batch into Events(). Call once per frame before reading;
		// each call replaces the current view without mutating any retained batch.
		void Poll();
		static constexpr std::size_t kMaxPollEvents = 64;
		static constexpr std::size_t kMaxPollBytes = 256 * 1024;
		static constexpr std::size_t kMaxPeerWaitingBytes = 1024 * 1024;

		// Share an immutable batch before handlers that may poll/disconnect transport.
		// Events() remains observable for the rest of this Poll; no payload copy occurs.
		[[nodiscard]] std::shared_ptr<const std::vector<NetEvent>> RetainEvents() const
		{
			if (m_events) { return m_events; }
			static const auto kEmpty = std::make_shared<const std::vector<NetEvent>>();
			return kEmpty;
		}

		// NAT traversal over this host's own socket, valid once Host or Connect has
		// succeeded. It lives here because it has to share the socket: the hole a punch
		// opens belongs to the socket that punched, so traversal done anywhere else
		// would open one for a port this transport never sends from.
		//
		// Null until there is a host. Creating one installs an intercept that consumes
		// STUN datagrams and passes everything else through untouched, so a transport
		// that never asks for traversal behaves exactly as it did before.
		[[nodiscard]] NatTraversal* Traversal() const
		{
#ifdef __EMSCRIPTEN__
			return nullptr;
#else
			return m_traversal.get();
#endif
		}

		[[nodiscard]] std::span<const NetEvent> Events() const
		{
			return m_events ? std::span<const NetEvent>(*m_events) : std::span<const NetEvent>{};
		}

		[[nodiscard]] NetRole Role() const
		{
			return m_role;
		}

		[[nodiscard]] bool IsActive() const
		{
			return m_role != NetRole::Offline;
		}

		// On a client, the id the host assigned us (0 until connected). On a host, 0.
		[[nodiscard]] ConnectionId LocalConnectionId() const
		{
			return m_localId;
		}

		void SetLocalConnectionId(ConnectionId id)
		{
			m_localId = id;
		}

		[[nodiscard]] std::string LastError() const
		{
			return m_lastError;
		}

		// Round-trip time to `peer`, in milliseconds, or 0 when there is no such link.
		//
		// ENet already measures this: every reliable packet is acknowledged, and the
		// peer keeps a smoothed round-trip estimate from those acknowledgements. Taking
		// it is strictly better than a ping message of our own would be - it costs no
		// packets at all, it is averaged over real traffic rather than over a probe that
		// competes with it, and it cannot disagree with the transport's own idea of the
		// link.
		//
		// On a CLIENT there is exactly one link and `peer` is ignored, matching how
		// Send() addresses the host. On a HOST it names the connection to measure; the
		// host's link to itself is not a link and reports 0.
		[[nodiscard]] std::uint32_t RoundTripMs(ConnectionId peer) const;

	private:
		_ENetPeer* PeerFor(ConnectionId id) const;

		_ENetHost* m_host = nullptr;
		_ENetPeer* m_serverPeer = nullptr; // client only
#ifndef __EMSCRIPTEN__
		std::unique_ptr<NatTraversal> m_traversal;
#else
		std::string m_gatewayUrl;
		std::string m_gatewayToken;
		std::string m_gatewayRoom;
		std::string m_gatewayTargetAlias;
		std::shared_ptr<WebSocketState> m_webSocket;
		std::unordered_set<ConnectionId> m_webPeers;
#endif
		NetRole m_role = NetRole::Offline;
		ConnectionId m_localId = kInvalidConnection;
		ConnectionId m_nextPeerId = 1;
		std::shared_ptr<std::vector<NetEvent>> m_events;
		std::string m_lastError;
		bool m_enetAcquired = false;
	};
} // namespace aether::net
