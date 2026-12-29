#include "net/NetTraversalSession.hpp"

#include <algorithm>
#include <utility>

#include "net/BroadcastSignaling.hpp"
#include "net/RendezvousChannel.hpp"
#include "net/RoomCode.hpp"
#include "net/TurnClient.hpp"
#include "utils/Logger.hpp"

namespace aether::net
{
	namespace
	{
		// How long to let the router answer before assuming it will not. This cannot
		// simply wait for PortMapping's own resolution: libplum's worker runs on real
		// wall-clock time with no caller-visible bound (see the "real router" test in
		// PortMappingTests.cpp, which allows it up to fifteen seconds), and a punch
		// fallback sitting ready to go must not be held hostage to however long that
		// takes on a router that will refuse anyway. Measured in the SIMULATED
		// seconds Tick() is called with, same as every other timeout in this file, so
		// a test can cross it in one call with no real waiting.
		constexpr float kMappingTimeoutSeconds = 5.0f;

		// How long to wait for ENet's own handshake once a path has opened. A punch
		// proves the hole exists; it says nothing about whether the CONNECT command
		// that follows it actually arrives, and a hole that closed in the interim
		// must not leave this sitting in Connecting forever.
		constexpr float kConnectingTimeoutSeconds = 10.0f;

		// How long to give a relay before deciding it never produced a path either -
		// generous, because TurnClient's own Allocate give-up (kMaxSendsPerTransaction
		// retries at RFC 5389 s7.2.1 backoff) alone can take upward of a minute against a
		// server that is simply not answering, and this budget has to outlast that AND
		// leave the peer a real chance to publish its own relayed candidate afterward.
		constexpr float kRelayTimeoutSeconds = 90.0f;
	} // namespace

	NetTraversalSession::NetTraversalSession(NetworkSubsystem& transport)
	      : m_transport(transport)
	{
	}

	void NetTraversalSession::ConfigureSignaling(SignalingBackend backend, std::string address)
	{
		m_backend = backend;
		m_signalingAddress = std::move(address);
		m_useInjectedChannel = false;
		m_ownedSignaling.reset();
		m_signaling = nullptr;
		m_signalingChosen = true;
	}

	void NetTraversalSession::ConfigureSignalingChannel(ISignalingChannel& channel)
	{
		m_ownedSignaling.reset();
		m_signaling = &channel;
		m_useInjectedChannel = true;
		m_signalingChosen = true;
	}

	void NetTraversalSession::SetRendezvousDefault(std::string host, std::uint16_t port)
	{
		// A default, never an override. The settings cascade is read on every
		// HostWithCode/JoinByCode - AFTER a game has had its chance to call
		// ConfigureSignaling - so applying this unconditionally would silently undo
		// the game's own choice on the second join of a session. Precedence, widest
		// to narrowest: what the game asked for, else what the machine is configured
		// for, else LAN broadcast, which needs no server at all.
		if (m_signalingChosen || host.empty())
		{
			return;
		}
		m_backend = SignalingBackend::Rendezvous;
		m_signalingAddress = host + ":" + std::to_string(port);
	}

	void NetTraversalSession::SetStunServer(std::string host, std::uint16_t port)
	{
		m_stunHost = std::move(host);
		m_stunPort = port;
	}

	void NetTraversalSession::SetTurnServer(std::string host, std::uint16_t port, std::string username, std::string password, bool allowRelay)
	{
		m_turnHost = std::move(host);
		m_turnPort = port;
		m_turnUsername = std::move(username);
		m_turnPassword = std::move(password);
		m_allowRelay = allowRelay;
	}

	void NetTraversalSession::Stop()
	{
		m_rendezvous.reset();
		m_portMapping.Release();
		if (m_ownedSignaling != nullptr)
		{
			m_ownedSignaling.reset();
			m_signaling = nullptr;
		}
		m_transport.Disconnect();
		m_joinInProgress = false;
		if (m_state != TraversalState::Failed)
		{
			m_state = TraversalState::Idle;
		}
	}

	void NetTraversalSession::ResetForNewAttempt()
	{
		// A caller may retry straight from Failed, and this class is driven directly
		// by tests with no NetworkContext-level guard above it - so every attempt
		// starts by unconditionally letting go of whatever the last one left behind
		// rather than trusting it is already clean.
		Stop();

		m_state = TraversalState::Idle;
		m_failure.clear();
		m_mappingElapsed = 0.0f;
		m_connectingElapsed = 0.0f;
		m_relayGuest.reset();
		m_relayPublished = false;
		m_relayElapsed = 0.0f;
		m_localPort = 0;
	}

	bool NetTraversalSession::EnsureSignalingChannel(const std::string& roomCode)
	{
		if (m_useInjectedChannel)
		{
			// A test (or a future hosted backend) already wired one up - see
			// ConfigureSignalingChannel.
			return true;
		}

		const SignalRole role = m_isHostRole ? SignalRole::Host : SignalRole::Guest;
		std::unique_ptr<ISignalingChannel> channel;
		if (m_backend == SignalingBackend::LanBroadcast)
		{
			auto broadcast = std::make_unique<BroadcastSignalingChannel>(roomCode, role);
			if (!broadcast->IsUsable())
			{
				Fail(broadcast->FailureReason());
				return false;
			}
			channel = std::move(broadcast);
		}
		else
		{
			auto rendezvous = std::make_unique<RendezvousChannel>(m_signalingAddress, roomCode, role);
			if (!rendezvous->IsUsable())
			{
				Fail(rendezvous->FailureReason());
				return false;
			}
			channel = std::move(rendezvous);
		}
		m_ownedSignaling = std::move(channel);
		m_signaling = m_ownedSignaling.get();
		return true;
	}

	bool NetTraversalSession::HostWithCode(std::string_view roomCode, std::uint16_t port, int maxConnections)
	{
		ResetForNewAttempt();

		const auto normalized = NormalizeRoomCode(roomCode);
		if (!normalized.has_value())
		{
			Fail("'" + std::string(roomCode) + "' is not a valid room code");
			return false;
		}
		m_isHostRole = true;
		if (!EnsureSignalingChannel(*normalized))
		{
			return false;
		}

		if (!m_transport.Host(port, maxConnections))
		{
			Fail(m_transport.LastError());
			return false;
		}
		// Never `port` itself: 0 asks the OS to choose, and a guest refuses an offer of port 0.
		m_localPort = m_transport.BoundPort();

		// The FIRST rung: ask the router, which needs no signalling channel and no
		// peer at all. Request() returning false means the library itself could not
		// start - not worth waiting on, so the ladder falls straight to the punch.
		if (m_portMapping.Request(m_localPort))
		{
			m_state = TraversalState::Mapping;
		}
		else
		{
			BeginSignalingAndPunch();
		}
		return true;
	}

	bool NetTraversalSession::JoinByCode(std::string_view roomCode)
	{
		ResetForNewAttempt();

		const auto normalized = NormalizeRoomCode(roomCode);
		if (!normalized.has_value())
		{
			Fail("'" + std::string(roomCode) + "' is not a valid room code");
			return false;
		}
		m_isHostRole = false;
		if (!EnsureSignalingChannel(*normalized))
		{
			return false;
		}

		if (!m_transport.Host(0, 1))
		{
			Fail("could not bind a local port to join from - " + m_transport.LastError());
			return false;
		}
		m_localPort = m_transport.BoundPort();

		// A joiner never needs PortMapping - nothing is ever dialled INTO a joiner,
		// only out of it - so the ladder starts at the second rung directly.
		m_joinInProgress = true;
		BeginSignalingAndPunch();
		return true;
	}

	void NetTraversalSession::BeginSignalingAndPunch(std::optional<NatTraversal::Endpoint> mappedEndpoint)
	{
		// A mapping whose endpoint is being carried as a candidate (the Mapped rung
		// below) must stay ALIVE: the address being advertised stops working the
		// moment it is released. Every other path here is a mapping that failed or
		// was abandoned - releasing those is what keeps the router from holding a
		// hole open for an attempt that will never use it.
		if (!mappedEndpoint.has_value())
		{
			m_portMapping.Release();
		}
		m_rendezvous.emplace(*m_transport.Traversal(), *m_signaling, m_localPort, mappedEndpoint,
		        m_isHostRole ? SignalRole::Host : SignalRole::Guest);
		m_rendezvous->Begin(m_stunHost, m_stunPort);
		m_state = TraversalState::Signaling;
	}

	void NetTraversalSession::TickMapping(float deltaSeconds)
	{
		m_portMapping.Tick();
		switch (m_portMapping.GetState())
		{
		case PortMapping::State::Mapped:
		{
			// A mapping is one more candidate, not a verdict. Its success reply comes
			// back over unauthenticated LAN protocols (UPnP/NAT-PMP/PCP), and a router
			// that reports a mapping the outside world cannot actually reach - double
			// NAT, CGNAT - or a LAN spoofer forging the reply would otherwise end the
			// ladder right here with nothing verified: this side would never hear the
			// peer again, never allocate a relay of its own, and a joiner whose punch
			// at the bogus address failed would burn its whole relay budget waiting
			// for an answer that cannot come. So the mapping's endpoint is published
			// (pinned to every publish - see NatRendezvous) and the ladder keeps
			// running. When the mapping is real the punch machinery is harmless - the
			// checks simply succeed, and a joiner that connects through the mapping
			// lands as a Connected event in TickRendezvous - and when it is not, the
			// ladder fails over to the relay like any other rung.
			std::optional<NatTraversal::Endpoint> mapped;
			if (const auto parsed = NatTraversal::ParseEndpoint(m_portMapping.ExternalHost(), m_portMapping.ExternalPort()))
			{
				mapped = parsed;
			}
			AE_INFO(LogCategory::App, "Net: router mapping acquired - publishing it as a candidate and keeping the punch armed");
			BeginSignalingAndPunch(mapped);
			break;
		}
		case PortMapping::State::Unavailable:
			BeginSignalingAndPunch();
			break;
		case PortMapping::State::Requesting:
			m_mappingElapsed += deltaSeconds;
			if (m_mappingElapsed >= kMappingTimeoutSeconds)
			{
				BeginSignalingAndPunch();
			}
			break;
		case PortMapping::State::Idle:
			// Request() always moves past Idle before this is ever ticked; treated
			// the same as an outright refusal if it somehow lands here anyway.
			BeginSignalingAndPunch();
			break;
		}
	}

	void NetTraversalSession::TickHost(float deltaSeconds)
	{
		// Runs until Stop, not until the first guest: the room stays open, and a guest who
		// cannot be reached is that guest's failure - ending here would close the socket
		// under everybody already playing.
		m_rendezvous->Tick(deltaSeconds);

		NatTraversal& traversal = *m_transport.Traversal();
		if (m_allowRelay && !m_turnHost.empty())
		{
			// shortcut: relays one guest per room, because a TurnRelaySocket stands for a
			// single peer; give each unreached guest its own when a second one needs it.
			if (!m_relayGuest.has_value())
			{
				m_relayGuest = traversal.TakeUnreachedGuest();
				if (m_relayGuest.has_value() && !traversal.BeginRelay(m_turnHost, m_turnPort, m_turnUsername, m_turnPassword))
				{
					AE_WARN(LogCategory::App, "Net: a guest could not be reached and neither could the relay - {}", traversal.RelayFailureReason());
				}
			}
			if (m_relayGuest.has_value() && !m_relayPublished && traversal.RelayState() == TurnClient::State::Allocated)
			{
				for (const NatTraversal::Endpoint& guest: *m_relayGuest)
				{
					traversal.PermitRelayPeer(guest);
				}
				m_rendezvous->PublishKnownCandidates();
				m_relayPublished = true;
			}
		}

		if (m_state == TraversalState::Connected)
		{
			return;
		}
		const bool connected = std::ranges::any_of(m_transport.Events(), [](const NetEvent& event) { return event.kind == NetEvent::Kind::Connected; });
		if (connected)
		{
			AE_INFO(LogCategory::App, "Net: the first guest has connected - the room stays open for more");
			m_state = TraversalState::Connected;
			return;
		}
		m_state = m_rendezvous->GetState() == NatRendezvous::State::Punching ? TraversalState::Punching : TraversalState::Signaling;
	}

	void NetTraversalSession::TickRendezvous(float deltaSeconds)
	{
		// Watched first, on every tick, exactly like TickRelay: since the Mapped
		// rung keeps the ladder running, a peer can complete ENet's handshake
		// through the mapping while THIS side's own punch at its candidates is
		// still failing - a joiner behind a symmetric NAT never answers a check
		// even though the mapping carries its CONNECT fine. A live connection
		// outranks whatever rung the ladder thinks it is on; without this check a
		// punch timeout below would Fail() and tear down a connection that is up.
		for (const NetEvent& event: m_transport.Events())
		{
			if (event.kind == NetEvent::Kind::Connected)
			{
				AE_INFO(LogCategory::App, "Net: connected while the ladder was still running");
				m_state = TraversalState::Connected;
				m_joinInProgress = false;
				return;
			}
			if (event.kind == NetEvent::Kind::Disconnected)
			{
				Fail("the connection closed before it finished - the punched path may have gone stale");
				return;
			}
		}
		m_rendezvous->Tick(deltaSeconds);
		const NatRendezvous::State state = m_rendezvous->GetState();
		if (state == NatRendezvous::State::Failed)
		{
			// Symmetric NAT or a peer who never joined - NatTraversal and NatRendezvous
			// already say which, plainly, in their own FailureReason (see
			// NatTraversal.hpp:27-30). Done with the punch either way: NatRendezvous
			// itself never retries past Failed (see its own class comment), but the
			// NatTraversal it wraps - and the socket m_transport shares with it - is
			// untouched by resetting just this wrapper, which is exactly what a relay
			// attempt needs: the same socket, one rung further down the ladder.
			const std::string punchFailure = m_rendezvous->FailureReason();
			m_rendezvous.reset();

			if (m_allowRelay && !m_turnHost.empty())
			{
				NatTraversal* traversal = m_transport.Traversal();
				if (traversal != nullptr && traversal->BeginRelay(m_turnHost, m_turnPort, m_turnUsername, m_turnPassword))
				{
					AE_INFO(LogCategory::App, "Net: the punch failed - trying the configured relay before giving up");
					m_relayPublished = false;
					m_relayElapsed = 0.0f;
					m_state = TraversalState::Relaying;
					return;
				}
				// BeginRelay refused outright - turnHost itself would not resolve. Named
				// specifically, because this is a DIFFERENT problem from the punch
				// failing (and a different fix: check turnHost/turnPort, not the punch's
				// own NAT-shaped advice) - see NatTraversal::BeginRelay.
				Fail("the punch failed and the configured relay '" + m_turnHost + "' could not be reached - "
				        + (traversal != nullptr ? traversal->RelayFailureReason() : std::string("no socket left to relay through")));
				return;
			}
			Fail(punchFailure);
			return;
		}
		if (state == NatRendezvous::State::Open)
		{
			const auto path = m_rendezvous->OpenPath();
			if (!path.has_value())
			{
				Fail("the path reported open named no endpoint");
				return;
			}
			// ConnectThrough is what turns the punched hole into a real ENet handshake,
			// and NetworkSubsystem.hpp:37-49 is explicit that this must never be
			// Connect(), which would rebind and discard the hole the punch just opened.
			// The host never dials (see TickHost): it is already listening, and this
			// CONNECT arrives at it exactly like any other inbound connection.
			if (!m_transport.ConnectThrough(*path))
			{
				Fail(m_transport.LastError());
				return;
			}
			m_connectingElapsed = 0.0f;
			m_state = TraversalState::Connecting;
			return;
		}
		m_state = (state == NatRendezvous::State::Punching) ? TraversalState::Punching : TraversalState::Signaling;
	}

	void NetTraversalSession::TickRelay(float deltaSeconds)
	{
		NatTraversal* traversal = m_transport.Traversal();
		if (traversal == nullptr)
		{
			Fail("the socket closed before the relay could reach the peer");
			return;
		}
		traversal->Tick(deltaSeconds);

		// Watched first, on every tick: a dial already under way may finish here.
		for (const NetEvent& event: m_transport.Events())
		{
			if (event.kind == NetEvent::Kind::Connected)
			{
				AE_INFO(LogCategory::App, "Net: connected through the relay");
				m_state = TraversalState::Connected;
				m_joinInProgress = false;
				return;
			}
			if (event.kind == NetEvent::Kind::Disconnected)
			{
				Fail("the connection closed before it finished - the relayed path may have gone stale");
				return;
			}
		}

		if (traversal->RelayState() == TurnClient::State::Failed)
		{
			// Distinct from every punch-failure reason above: a relay that never
			// answers, or refuses the configured credentials, is a problem with the
			// relay - naming it is what lets a player fix THAT rather than re-check a
			// router setting that was never the issue here.
			Fail("the relay '" + m_turnHost + "' did not answer - " + traversal->RelayFailureReason());
			return;
		}

		if (!m_relayPublished && traversal->RelayState() == TurnClient::State::Allocated)
		{
			// Permitting every candidate the peer already offered - exactly what the
			// punch was tried against, see NatTraversal::PeerCandidates - is what lets
			// ITS packets through this new address at all; without a permission the
			// relay drops them, punch or no punch.
			for (const NatTraversal::Endpoint& peer: traversal->PeerCandidates())
			{
				traversal->PermitRelayPeer(peer);
			}
			// The relayed transport address is just another candidate - see
			// NatTraversal.hpp - so it goes out over the exact same channel the LAN and
			// reflexive candidates already did.
			CandidateSet candidates;
			candidates.endpoints = NatTraversal::LocalCandidates(m_localPort);
			if (const auto relayed = traversal->RelayedEndpoint())
			{
				candidates.endpoints.push_back(*relayed);
			}
			m_signaling->Publish(candidates);
			m_relayPublished = true;

			// RelayConnectEndpoint() is what must be dialled here: ENet's own sends have
			// to land on the loopback bridge, never on RelayedEndpoint() itself, which is
			// the address just published above for the HOST to use instead (see
			// NatTraversal.hpp and TurnRelaySocket.hpp for why confusing the two breaks
			// the relay).
			if (const auto connectEndpoint = traversal->RelayConnectEndpoint())
			{
				if (m_transport.ConnectThrough(*connectEndpoint))
				{
					m_connectingElapsed = 0.0f;
					m_state = TraversalState::Connecting;
					return;
				}
			}
		}

		// The host may have brought up a relay of its own, whose address arrives here
		// exactly like any other candidate, just later, over the same channel. Only one
		// that was NOT already tried during the punch is worth a fresh ConnectThrough:
		// anything already in PeerCandidates() is one this socket already failed to
		// reach directly, and dialling it again would only repeat that failure.
		if (const auto offered = m_signaling->Poll())
		{
			const std::vector<NatTraversal::Endpoint> alreadyTried = traversal->PeerCandidates();
			for (const NatTraversal::Endpoint& candidate: offered->endpoints)
			{
				if (std::ranges::find(alreadyTried, candidate) != alreadyTried.end())
				{
					continue;
				}
				if (m_transport.ConnectThrough(candidate))
				{
					m_connectingElapsed = 0.0f;
					m_state = TraversalState::Connecting;
					return;
				}
			}
		}

		m_relayElapsed += deltaSeconds;
		if (m_relayElapsed >= kRelayTimeoutSeconds)
		{
			Fail("the relay never produced a path to the peer");
		}
	}

	void NetTraversalSession::TickConnecting(float deltaSeconds)
	{
		PumpRelay(deltaSeconds);
		for (const NetEvent& event: m_transport.Events())
		{
			if (event.kind == NetEvent::Kind::Connected)
			{
				AE_INFO(LogCategory::App, "Net: connected over a punched path");
				m_state = TraversalState::Connected;
				m_joinInProgress = false;
				return;
			}
			if (event.kind == NetEvent::Kind::Disconnected)
			{
				Fail("the connection closed before it finished - the punched path may have gone stale");
				return;
			}
		}
		m_connectingElapsed += deltaSeconds;
		if (m_connectingElapsed >= kConnectingTimeoutSeconds)
		{
			Fail("timed out completing the connection after the path opened");
		}
	}

	void NetTraversalSession::PumpRelay(float deltaSeconds)
	{
		// With the punch over, this only moves a relay's packets and keeps its allocation
		// alive - and a relayed link is silent without it.
		if (NatTraversal* traversal = m_transport.Traversal())
		{
			traversal->Tick(deltaSeconds);
		}
	}

	void NetTraversalSession::Tick(float deltaSeconds)
	{
		if (m_isHostRole && m_rendezvous.has_value())
		{
			TickHost(deltaSeconds);
			return;
		}
		switch (m_state)
		{
		case TraversalState::Idle:
		case TraversalState::Failed:
			break; // nothing left to drive
		case TraversalState::Connected:
			PumpRelay(deltaSeconds);
			break;
		case TraversalState::Mapping:
			TickMapping(deltaSeconds);
			break;
		case TraversalState::Signaling:
		case TraversalState::Punching:
			TickRendezvous(deltaSeconds);
			break;
		case TraversalState::Relaying:
			TickRelay(deltaSeconds);
			break;
		case TraversalState::Connecting:
			TickConnecting(deltaSeconds);
			break;
		}
	}

	void NetTraversalSession::Fail(std::string reason)
	{
		m_failure = std::move(reason);
		m_state = TraversalState::Failed;
		AE_WARN(LogCategory::App, "Net: could not reach the peer - {}", m_failure);

		// A failed attempt must not leave the socket half set up: it would go on
		// claiming NetRole::Host for a joiner that connected to nobody (see
		// JoinInProgress), and a caller would otherwise have to remember to close it
		// by hand before HostWithCode/JoinByCode can be tried again.
		m_rendezvous.reset();
		m_portMapping.Release();
		m_transport.Disconnect();
		m_joinInProgress = false;
	}
} // namespace aether::net
