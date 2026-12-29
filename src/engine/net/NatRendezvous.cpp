#include "net/NatRendezvous.hpp"

#include <algorithm>

#include "net/RendezvousChannel.hpp"

namespace aether::net
{
	namespace
	{
		// How long to wait for the peer to say anything at all. Distinct from the punch
		// timeout underneath: a peer that never publishes and a peer that publishes but
		// cannot be reached are different failures, and telling someone to check their
		// NAT when their friend simply has not pressed Join yet is a wasted evening.
		constexpr float kPeerTimeout = 20.0f;

		// Inside the 30 seconds that a home router may drop an idle UDP mapping after, and
		// well inside the two minutes a rendezvous server remembers a silent peer for.
		constexpr float kHostRefreshInterval = 20.0f;
	} // namespace

	NatRendezvous::NatRendezvous(NatTraversal& traversal, ISignalingChannel& channel, std::uint16_t localPort,
	        std::optional<Endpoint> pinnedCandidate, SignalRole role)
	      : m_traversal(traversal),
	        m_channel(channel),
	        m_localPort(localPort),
	        m_role(role),
	        m_pinnedCandidate(pinnedCandidate)
	{
	}

	void NatRendezvous::PublishKnownCandidates()
	{
		CandidateSet set;
		set.endpoints = NatTraversal::LocalCandidates(m_localPort);
		if (const auto reflexive = m_traversal.PublicEndpoint())
		{
			set.endpoints.push_back(*reflexive);
		}
		// Rides on every publish, not just the first: a channel's later publish
		// REPLACES what it holds (see LocalSignalingChannel::Publish), so a mapping's
		// endpoint mentioned once and never again would vanish exactly when the
		// reflexive one arrived.
		if (m_pinnedCandidate)
		{
			set.endpoints.push_back(*m_pinnedCandidate);
		}
		if (const auto relayed = m_traversal.RelayedEndpoint())
		{
			set.endpoints.push_back(*relayed);
		}
		if (!set.endpoints.empty())
		{
			set.from = m_role;
			m_channel.Publish(set);
		}
	}

	void NatRendezvous::Begin(const std::string& stunHost, std::uint16_t stunPort)
	{
		m_begun = true;
		m_elapsed = 0.0f;
		m_timedOut = false;
		m_failure.clear();
		m_peerCandidates.clear();
		m_publishedPublic.reset();
		m_punchStarted = false;

		// Said before asking. A peer on the same network can act on this straight away,
		// and one behind a NAT loses nothing by hearing the LAN addresses first.
		PublishKnownCandidates();

		if (stunHost.empty())
		{
			// No NAT to ask about. Local candidates are the whole offer, and the peer's
			// answer is all that is still wanted.
			return;
		}
		m_traversal.BeginDiscovery(stunHost, stunPort);
	}

	void NatRendezvous::TickHost(float deltaSeconds)
	{
		m_elapsed += deltaSeconds;
		m_traversal.Tick(deltaSeconds);

		const bool refresh = m_elapsed >= kHostRefreshInterval;
		if (refresh)
		{
			m_elapsed = 0.0f;
			m_traversal.RefreshPublicEndpoint();
		}
		if (refresh || m_publishedPublic != m_traversal.PublicEndpoint())
		{
			m_publishedPublic = m_traversal.PublicEndpoint();
			PublishKnownCandidates();
		}
		if (const auto offered = m_channel.Poll())
		{
			m_traversal.Invite(offered->endpoints);
		}
	}

	void NatRendezvous::Tick(float deltaSeconds)
	{
		if (!m_begun || m_timedOut)
		{
			return;
		}
		if (m_role == SignalRole::Host)
		{
			TickHost(deltaSeconds);
			return;
		}

		const State state = m_traversal.GetState();
		if (state == State::Open)
		{
			return;
		}
		// A failure before any punch was attempted is discovery giving up, not the
		// traversal doing so: an unreachable STUN server costs the public candidate and
		// nothing else, and the peer's address on our own network is still worth trying.
		// Only a failed punch is terminal.
		if (state == State::Failed && m_punchStarted)
		{
			return;
		}

		m_elapsed += deltaSeconds;
		m_traversal.Tick(deltaSeconds);

		// Discovery answering is news the peer needs: until it has our public endpoint it
		// has nothing outside our LAN to punch at.
		if (m_publishedPublic != m_traversal.PublicEndpoint())
		{
			m_publishedPublic = m_traversal.PublicEndpoint();
			PublishKnownCandidates();
		}

		if (const auto offered = m_channel.Poll())
		{
			// Folded through the same capped, deduping AccumulateCandidates the
			// channels use, not a private copy of the rule: distinct endpoints do
			// not dedupe, and ports 1..65535 are free to anyone who has learned the
			// room, so an uncapped accumulator here grows without bound, re-arms
			// BeginPunch (and its timeout) on every growth, and sprays a datagram at
			// each new address on every retry - this machine, aimed by a stranger.
			// At the cap nothing is ever new again, so the window below expires on
			// its own.
			const bool grew = AccumulateCandidates(m_peerCandidates, *offered);
			// Restarted only when something genuinely new arrived. A candidate that has
			// not been tried deserves the full punch window, but a peer republishing the
			// same list must not be able to hold the attempt open forever.
			if (grew)
			{
				m_punchStarted = true;
				m_traversal.BeginPunch(m_peerCandidates);
			}
		}

		if (m_peerCandidates.empty() && m_elapsed >= kPeerTimeout)
		{
			m_timedOut = true;
			m_failure = "the peer never offered an address - it may not have joined yet";
		}
	}

	NatRendezvous::State NatRendezvous::GetState() const
	{
		if (m_timedOut)
		{
			return State::Failed;
		}
		if (m_role == SignalRole::Host)
		{
			return m_traversal.HasInvitations() ? State::Punching : State::Discovering;
		}
		const State state = m_traversal.GetState();
		// Discovery having given up is not the rendezvous having given up - see Tick. It
		// must not be reported as one, or a caller watching for Failed abandons an attempt
		// that is still perfectly capable of succeeding over the LAN.
		if (state == State::Failed && !m_punchStarted)
		{
			return State::Discovering;
		}
		return state;
	}

	std::optional<NatRendezvous::Endpoint> NatRendezvous::OpenPath() const
	{
		return m_traversal.OpenPath();
	}

	const std::string& NatRendezvous::FailureReason() const
	{
		return m_timedOut ? m_failure : m_traversal.FailureReason();
	}
} // namespace aether::net
