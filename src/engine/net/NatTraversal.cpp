#include "net/NatTraversal.hpp"

#include <algorithm>
#include <iterator>
#include <map>
#include <mutex>
#include <utility>

#include <enet/enet.h>

#include "net/Signaling.hpp"
#include "net/TurnRelaySocket.hpp"
#include "net/EnetInit.hpp"
#include "utils/Logger.hpp"

namespace aether::net
{
	namespace
	{
		// ENet gives the intercept callback nothing but the host, and ENetHost has no
		// user-data field to hang an owner off. So the owner is looked up here.
		std::mutex g_registryMutex;
		std::map<_ENetHost*, NatTraversal*>& Registry()
		{
			static std::map<_ENetHost*, NatTraversal*> registry;
			return registry;
		}

		// How often an unanswered request goes out again, and how long before giving up.
		// UDP drops datagrams and a punch is a race between two NATs, so one send proves
		// nothing; equally, retrying forever leaves a player staring at a spinner when
		// the honest answer is that their NAT cannot do this.
		constexpr float kRetryInterval = 0.25f;
		constexpr float kDiscoveryTimeout = 5.0f;
		constexpr float kPunchTimeout = 10.0f;

		// As many guests as a rendezvous room holds. With kMaxCandidates it bounds how many
		// addresses strangers who know the room code can have this machine send to.
		constexpr std::size_t kMaxInvitations = 16;

		// Every machine offers its own 127.0.0.1, so it says nothing about which guest this is.
		bool IsLoopback(const NatTraversal::Endpoint& e)
		{
			return (ENET_NET_TO_HOST_32(e.host) >> 24) == 127;
		}

		stun::Endpoint ToStun(const NatTraversal::Endpoint& e)
		{
			// ENet keeps `host` in network order and `port` in host order; STUN wants
			// both in host order.
			return stun::Endpoint{ENET_NET_TO_HOST_32(e.host), e.port};
		}

		NatTraversal::Endpoint FromStun(const stun::Endpoint& e)
		{
			return NatTraversal::Endpoint{ENET_HOST_TO_NET_32(e.address), e.port};
		}
	} // namespace

	NatTraversal::NatTraversal(_ENetHost* host)
	      : m_host(host)
	{
		if (m_host == nullptr)
		{
			Fail("no ENet host");
			return;
		}
		{
			const std::scoped_lock lock(g_registryMutex);
			Registry()[m_host] = this;
		}
		// Exact signature, no cast: calling through a function pointer cast to a
		// different parameter type is undefined, and ENET_CALLBACK carries a calling
		// convention on some targets that a cast would quietly discard.
		m_host->intercept = &NatTraversal::InterceptThunk;
	}

	NatTraversal::~NatTraversal()
	{
		if (m_host == nullptr)
		{
			return;
		}
		// Best-effort: tells the relay to drop the allocation now rather than waiting out
		// its LIFETIME, exactly like TurnClient::Release() documents. Goes out over
		// TurnRelaySocket's own relay-facing socket, independent of m_host entirely, so
		// the ordering here relative to clearing the intercept below is not load-bearing -
		// it just reads naturally as "tear down the relay, then the punch machinery".
		if (m_relay != nullptr)
		{
			m_relay->Release();
		}
		// Cleared before deregistering: leaving the callback installed against a freed
		// owner is a use-after-free on the next datagram, which would arrive during an
		// ordinary poll long after anyone was thinking about traversal.
		m_host->intercept = nullptr;
		const std::scoped_lock lock(g_registryMutex);
		Registry().erase(m_host);
	}

	int NatTraversal::InterceptThunk(_ENetHost* host, _ENetEvent* /*event*/)
	{
		NatTraversal* self = nullptr;
		{
			const std::scoped_lock lock(g_registryMutex);
			const auto it = Registry().find(host);
			if (it == Registry().end())
			{
				return 0;
			}
			self = it->second;
		}

		const Endpoint from{host->receivedAddress.host, host->receivedAddress.port};
		const std::span<const std::byte> data{reinterpret_cast<const std::byte*>(host->receivedData), host->receivedDataLength};
		return self->OnDatagram(from, data) ? 1 : 0;
	}

	void NatTraversal::Send(const Endpoint& to, std::span<const std::uint8_t> bytes)
	{
		ENetAddress address{};
		address.host = to.host;
		address.port = to.port;

		ENetBuffer buffer{};
		buffer.data = const_cast<std::uint8_t*>(bytes.data());
		buffer.dataLength = bytes.size();
		enet_socket_send(m_host->socket, &address, &buffer, 1);
	}

	void NatTraversal::Fail(std::string reason)
	{
		m_state = State::Failed;
		m_failure = std::move(reason);
		AE_WARN(LogCategory::App, "NAT traversal failed: {}", m_failure);
	}

	bool NatTraversal::BeginDiscovery(const std::string& stunHost, std::uint16_t stunPort)
	{
		if (m_host == nullptr)
		{
			return false;
		}

		ENetAddress resolved{};
		if (enet_address_set_host(&resolved, stunHost.c_str()) != 0)
		{
			Fail("could not resolve STUN server '" + stunHost + "'");
			return false;
		}
		m_stunServer = Endpoint{resolved.host, stunPort};
		m_discoveryId = stun::MakeTransactionId();
		m_public.reset();
		m_state = State::Discovering;
		m_elapsed = 0.0f;
		m_sinceRetry = kRetryInterval; // send immediately on the next Tick
		m_attempts = 0;
		return true;
	}

	void NatTraversal::BeginPunch(std::span<const Endpoint> peerCandidates)
	{
		if (m_host == nullptr || peerCandidates.empty())
		{
			Fail("no peer candidates to punch toward");
			return;
		}

		// Every candidate gets its own transaction id, so the answer identifies which
		// path opened rather than only that one of them did. Capped here as well as at
		// every accumulator above: this method turns a candidate into unsolicited
		// datagrams on a 250ms timer, so a caller handing in an over-long span must not
		// be able to arm more of them than the wire-side cap ever allows through.
		m_checks.clear();
		m_checks.reserve(std::min(peerCandidates.size(), kMaxCandidates));
		for (const Endpoint& candidate: peerCandidates)
		{
			if (m_checks.size() >= kMaxCandidates)
			{
				break;
			}
			m_checks.push_back(Check{candidate, stun::MakeTransactionId()});
		}
		m_open.reset();
		m_state = State::Punching;
		m_elapsed = 0.0f;
		m_sinceRetry = kRetryInterval;
		m_attempts = 0;
	}

	void NatTraversal::Invite(std::span<const Endpoint> guestCandidates)
	{
		if (m_host == nullptr || guestCandidates.empty())
		{
			return;
		}

		// A guest offers twice, its LAN addresses and then its public one, and both offers
		// belong to one invitation.
		const auto sameGuest = [&](const Invitation& invitation) {
			return std::ranges::any_of(invitation.checks, [&](const Check& check) {
				return !IsLoopback(check.target) && std::ranges::find(guestCandidates, check.target) != guestCandidates.end();
			});
		};
		auto invitation = std::ranges::find_if(m_invitations, sameGuest);
		if (invitation == m_invitations.end())
		{
			if (m_invitations.size() >= kMaxInvitations)
			{
				return;
			}
			invitation = m_invitations.insert(m_invitations.end(), Invitation{});
		}

		for (const Endpoint& candidate: guestCandidates)
		{
			if (invitation->checks.size() >= kMaxCandidates)
			{
				break;
			}
			if (std::ranges::find(invitation->checks, candidate, &Check::target) == invitation->checks.end())
			{
				invitation->checks.push_back(Check{candidate, stun::MakeTransactionId()});
				invitation->elapsed = 0.0f;
				invitation->sinceRetry = kRetryInterval;
			}
		}
	}

	std::optional<std::vector<NatTraversal::Endpoint>> NatTraversal::TakeUnreachedGuest()
	{
		return std::exchange(m_unreachedGuest, std::nullopt);
	}

	void NatTraversal::RefreshPublicEndpoint()
	{
		if (m_host != nullptr && m_state == State::Discovered)
		{
			m_discoveryId = stun::MakeTransactionId();
			Send(m_stunServer, stun::BuildBindingRequest(m_discoveryId));
		}
	}

	bool NatTraversal::BeginRelay(const std::string& turnHost, std::uint16_t turnPort, std::string username, std::string password)
	{
		if (m_host == nullptr)
		{
			return false;
		}

		ENetAddress resolved{};
		if (enet_address_set_host(&resolved, turnHost.c_str()) != 0)
		{
			m_relay.reset();
			m_relayResolveFailure = "could not resolve TURN server '" + turnHost + "'";
			return false;
		}

		// ENetHost::address is not reliable here - see this class's own comment and
		// TurnRelaySocket.hpp's ctor comment - so the loopback bridge is built from the
		// socket's own actual bound port instead.
		ENetAddress boundAddress{};
		if (enet_socket_get_address(m_host->socket, &boundAddress) != 0)
		{
			m_relay.reset();
			m_relayResolveFailure = "could not read this socket's own bound port";
			return false;
		}

		const Endpoint server{resolved.host, turnPort};
		m_relayResolveFailure.clear();
		// TurnRelaySocket opens its OWN dedicated socket pair rather than going through
		// Send() below - see BeginRelay's own declaration comment for why that is
		// correct here and not a violation of this class's socket-sharing rule.
		m_relay = std::make_unique<TurnRelaySocket>(boundAddress.port, ToStun(server), std::move(username), std::move(password));
		if (!m_relay->IsValid())
		{
			// Treated exactly like a resolve failure - see TurnRelaySocket::IsValid()'s
			// own comment: nothing to poll, and the caller must not proceed.
			m_relayResolveFailure = "could not open the relay proxy's local sockets";
			m_relay.reset();
			return false;
		}
		m_relay->BeginAllocate();
		return true;
	}

	TurnClient::State NatTraversal::RelayState() const
	{
		return m_relay ? m_relay->RelayState() : TurnClient::State::Idle;
	}

	std::optional<NatTraversal::Endpoint> NatTraversal::RelayedEndpoint() const
	{
		if (m_relay == nullptr)
		{
			return std::nullopt;
		}
		if (const auto relayed = m_relay->RelayedEndpoint())
		{
			return FromStun(*relayed);
		}
		return std::nullopt;
	}

	std::optional<NatTraversal::Endpoint> NatTraversal::RelayConnectEndpoint() const
	{
		if (m_relay == nullptr)
		{
			return std::nullopt;
		}
		ENetAddress loopback{};
		enet_address_set_host_ip(&loopback, "127.0.0.1"); // a literal dotted quad; cannot fail
		return Endpoint{loopback.host, m_relay->ProxyPort()};
	}

	const std::string& NatTraversal::RelayFailureReason() const
	{
		// m_relay outlives BeginRelay's own resolve failure - once it exists, IT is the
		// authority on why relaying failed (a bad username/password, a server that never
		// answered), not the stale text from a resolve that, by definition, succeeded.
		return m_relay != nullptr ? m_relay->FailureReason() : m_relayResolveFailure;
	}

	void NatTraversal::PermitRelayPeer(const Endpoint& peer)
	{
		if (m_relay != nullptr)
		{
			m_relay->PermitPeer(ToStun(peer));
		}
	}

	std::vector<NatTraversal::Endpoint> NatTraversal::PeerCandidates() const
	{
		std::vector<Endpoint> candidates;
		candidates.reserve(m_checks.size());
		for (const Check& check: m_checks)
		{
			candidates.push_back(check.target);
		}
		return candidates;
	}

	bool NatTraversal::OnDatagram(const Endpoint& from, std::span<const std::byte> data)
	{
		switch (stun::Classify(data))
		{
			case stun::MessageKind::BindingRequest:
			{
				// A peer checking whether it can reach us. Answering is half of the
				// punch: our reply is what tells it the path works, and the request
				// itself has already opened our side of the hole toward it.
				const auto id = stun::ReadTransactionId(data);
				if (!id.has_value())
				{
					return false;
				}
				const auto response = stun::BuildBindingResponse(*id, ToStun(from));
				Send(from, response);
				return true;
			}
			case stun::MessageKind::BindingSuccess:
			{
			for (Invitation& invitation: m_invitations)
			{
				const auto answered = std::ranges::find_if(invitation.checks, [&](const Check& c) { return from == c.target && stun::ParseBindingResponse(data, c.id).has_value(); });
				if (answered != invitation.checks.end())
				{
					invitation.answered = invitation.answered || !IsLoopback(from);
					return true;
				}
			}
			if (m_state == State::Discovering || m_state == State::Discovered)
			{
				// Pinned to the server the request went to: only the STUN server
				// was ever told that transaction id, so a success naming it from
				// any other source is a stranger answering a question it was not
				// asked - accepting it would let them choose this socket's
				// "public" endpoint, which is then published to the peer.
				if (from.host != m_stunServer.host || from.port != m_stunServer.port)
				{
					return false;
				}
				if (const auto reflexive = stun::ParseBindingResponse(data, m_discoveryId))
				{
					m_public = FromStun(*reflexive);
					if (m_state != State::Discovered)
					{
						m_state = State::Discovered;
						AE_INFO(LogCategory::App, "NAT traversal: public endpoint discovered on this socket.");
					}
					return true;
				}
				return false;
			}
			if (m_state == State::Punching)
			{
				// Matched by transaction id AND by the candidate the request was
				// sent to: a reply can only come back from an address the check
				// actually reached, so one naming the right transaction from
				// anywhere else is a stranger claiming a path it is not on -
				// accepting it would aim m_open (and the connect that follows) at
				// an address nobody agreed to. A peer whose NAT rewrites the reply
				// source fails its check on this side and opens its own instead,
				// which is the direction a connect runs through anyway.
				const auto match = std::ranges::find_if(m_checks, [&](const Check& c) { return (from.host == c.target.host && from.port == c.target.port) && stun::ParseBindingResponse(data, c.id).has_value(); });
				if (match == m_checks.end())
				{
					return false;
				}
				m_open = from;
				m_state = State::Open;
				AE_INFO(LogCategory::App, "NAT traversal: a path to the peer is open.");
				return true;
			}
			return false;
		}
			case stun::MessageKind::Other:
				// Neither a Binding Request nor a Binding Success, but that covers
				// everything ELSE STUN-shaped too - TURN's Allocate/Refresh/
				// CreatePermission/ChannelBind replies and Data indications all use
				// the same 20-byte header with a different method, and ChannelData
				// (RFC 5766 s11.4) does not look like STUN at all. Back when a relay
				// shared this host's socket, THIS is where its control traffic used to
				// land; now BeginRelay hands the whole relay leg to a TurnRelaySocket
				// with its own dedicated relay-facing socket (see NatTraversal.hpp's
				// class comment), so nothing this switch ever classifies as Other
				// belongs to this class - falls through to "not ours" below.
				break;
		}

		// Anything else is ENet's, or nobody's. Returning false leaves it to ENet, which
		// is the only safe default: swallowing a datagram that was not ours would look
		// exactly like packet loss to the layer that was waiting for it.
		return false;
	}

	void NatTraversal::Tick(float deltaSeconds)
	{
		// Independent of m_state below - see the field comment on m_relay. A relay tried
		// after a punch has already failed must keep retransmitting/refreshing on its own
		// clock even though m_state is sitting at Failed forever.
		if (m_relay != nullptr)
		{
			m_relay->Tick(deltaSeconds);
		}

		for (Invitation& invitation: m_invitations)
		{
			invitation.elapsed += deltaSeconds;
			invitation.sinceRetry += deltaSeconds;
			if (invitation.sinceRetry >= kRetryInterval)
			{
				invitation.sinceRetry = 0.0f;
				for (const Check& check: invitation.checks)
				{
					Send(check.target, stun::BuildBindingRequest(check.id));
				}
			}
			if (invitation.elapsed >= kPunchTimeout && !invitation.answered)
			{
				auto& unreached = m_unreachedGuest.emplace();
				std::ranges::transform(invitation.checks, std::back_inserter(unreached), &Check::target);
			}
		}
		std::erase_if(m_invitations, [](const Invitation& invitation) { return invitation.elapsed >= kPunchTimeout; });

		if (m_state != State::Discovering && m_state != State::Punching)
		{
			return;
		}

		m_elapsed += deltaSeconds;
		m_sinceRetry += deltaSeconds;

		const float timeout = m_state == State::Discovering ? kDiscoveryTimeout : kPunchTimeout;
		if (m_elapsed >= timeout)
		{
			if (m_state == State::Discovering)
			{
				Fail("the STUN server did not answer; this socket's public address is unknown");
			}
			else
			{
				// Named specifically, because "connection failed" sends a player
				// hunting through their router for a setting that will not help.
				Fail("no path to the peer opened - a NAT on one side is likely symmetric, which needs a relay rather than port forwarding");
			}
			return;
		}

		if (m_sinceRetry < kRetryInterval)
		{
			return;
		}
		m_sinceRetry = 0.0f;
		++m_attempts;

		if (m_state == State::Discovering)
		{
			Send(m_stunServer, stun::BuildBindingRequest(m_discoveryId));
			return;
		}

		// Every candidate is checked on every retry rather than tried in turn: the peer
		// is punching at the same moment, and the pair only opens if both sides have sent
		// toward each other, so serialising the attempts halves the chance of overlap.
		for (const Check& check: m_checks)
		{
			Send(check.target, stun::BuildBindingRequest(check.id));
		}
	}

	std::optional<NatTraversal::Endpoint> NatTraversal::ParseEndpoint(const std::string& address, std::uint16_t port)
	{
		ENetAddress parsed{};
		if (enet_address_set_host_ip(&parsed, address.c_str()) != 0)
		{
			return std::nullopt;
		}
		return Endpoint{parsed.host, port};
	}

	std::string NatTraversal::FormatAddress(const Endpoint& endpoint)
	{
		ENetAddress address{};
		address.host = endpoint.host;
		address.port = endpoint.port;
		char text[64] = {};
		if (enet_address_get_host_ip(&address, text, sizeof(text)) != 0)
		{
			return {};
		}
		return text;
	}

	std::vector<NatTraversal::Endpoint> NatTraversal::LocalCandidates(std::uint16_t port)
	{
		std::vector<Endpoint> out;
		// This public static query can run before any transport/channel exists.
		// Own platform socket initialization instead of relying on unrelated users
		// (such as a development profiler) to have initialized Winsock first.
		if (!AcquireEnet())
		{
			AE_WARN(LogCategory::App, "Cannot discover local candidates: ENet platform initialization failed");
			return out;
		}
		struct ReleasePlatform
		{
			~ReleasePlatform() { ReleaseEnet(); }
		} releasePlatform;
		const auto add = [&out, port](std::uint32_t host) {
			if (host == 0)
			{
				return;
			}
			const Endpoint candidate{host, port};
			if (std::ranges::find(out, candidate) == out.end())
			{
				out.push_back(candidate);
			}
		};

		// The address the routing table would actually use to leave this machine.
		//
		// Asked this way rather than by enumerating adapters, because enumerating is
		// platform code - GetAdaptersAddresses here, getifaddrs there - and because a
		// machine with a VPN up, a virtual switch, and both Wi-Fi and Ethernet has
		// several answers of which only one is right. Connecting a UDP socket sends
		// nothing; it only asks the kernel which local address it WOULD send from, which
		// is precisely the question. The destination is documentation space, so even a
		// misread cannot aim anything at a real host.
		if (const ENetSocket probe = enet_socket_create(ENET_SOCKET_TYPE_DATAGRAM); probe != ENET_SOCKET_NULL)
		{
			ENetAddress routable{};
			if (enet_address_set_host_ip(&routable, "203.0.113.1") == 0)
			{
				routable.port = 9;
				ENetAddress local{};
				if (enet_socket_connect(probe, &routable) == 0 && enet_socket_get_address(probe, &local) == 0)
				{
					add(local.host);
				}
			}
			enet_socket_destroy(probe);
		}

		// The machine's own name, as a fallback and as a second opinion. On a host with
		// one interface this is the same answer; on one where the route probe failed -
		// no default route at all, which is a LAN with no internet - it is the only one.
		ENetAddress named{};
		if (enet_address_set_host(&named, "localhost") == 0)
		{
			add(named.host);
		}
		return out;
	}
} // namespace aether::net
