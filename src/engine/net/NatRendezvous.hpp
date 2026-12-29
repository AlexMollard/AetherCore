#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "net/NatTraversal.hpp"
#include "net/Signaling.hpp"

namespace aether::net
{
	// Runs the whole traversal to a conclusion: find out what this socket looks like from
	// outside, tell the peer, hear what the peer looks like, and punch at it.
	//
	// The pieces underneath are each usable alone and each testable alone, which is why
	// they are separate - but nobody wants to hand-drive four state machines in the right
	// order to join a game. This is that order, written once.
	//
	// The ordering matters in a way that is easy to get wrong. Local candidates are
	// published immediately rather than after STUN answers, because two players on one
	// network need nothing from a STUN server and should not wait five seconds for one
	// that may be unreachable. And punching starts the moment the peer's candidates
	// arrive, not once our own discovery finishes: our public endpoint is what the PEER
	// needs in order to punch at us, and is not needed to punch at it.
	class NatRendezvous
	{
	public:
		using Endpoint = NatTraversal::Endpoint;
		using State = NatTraversal::State;

		// Neither reference is owned; both must outlive this. `localPort` is the port the
		// transport is bound to, which is what a peer on the same LAN must be told - the
		// public port a NAT invents is no use to it. `pinnedCandidate` is one more
		// address this same socket is reachable on that no discovery here will ever
		// learn - a router mapping's external endpoint (see NetTraversalSession's
		// Mapping rung) - carried on every publish so a later one, which replaces what
		// the channel holds, cannot drop it.
		//
		// A Guest looks for one peer and stops: Open or Failed. A Host keeps the room open
		// for as long as it is ticked - it re-announces itself, invites every guest that
		// offers (see NatTraversal::Invite), and is never Failed by one that does not come.
		NatRendezvous(NatTraversal& traversal, ISignalingChannel& channel, std::uint16_t localPort,
		        std::optional<Endpoint> pinnedCandidate = std::nullopt, SignalRole role = SignalRole::Guest);

		// Publishes everything this socket is reachable on now, a relay included.
		void PublishKnownCandidates();

		// Publishes local candidates and starts discovery. An empty `stunHost` skips
		// discovery entirely, which is the LAN case: there is no NAT to ask about.
		void Begin(const std::string& stunHost, std::uint16_t stunPort = 3478);

		// Drives both halves. Call once per frame with real seconds.
		void Tick(float deltaSeconds);

		[[nodiscard]] State GetState() const;
		[[nodiscard]] std::optional<Endpoint> OpenPath() const;
		[[nodiscard]] const std::string& FailureReason() const;

	private:
		void TickHost(float deltaSeconds);

		NatTraversal& m_traversal;
		ISignalingChannel& m_channel;
		std::uint16_t m_localPort = 0;

		bool m_begun = false;
		SignalRole m_role = SignalRole::Guest;
		std::optional<Endpoint> m_publishedPublic;
		// Separates "discovery gave up" from "the punch gave up". Only the latter ends
		// the attempt; the former just means one candidate fewer to offer.
		bool m_punchStarted = false;
		// Accumulated rather than replaced: a peer may publish twice - once with its LAN
		// addresses and again once STUN has answered it - and the second message must add
		// to the first rather than discard candidates that might have been the ones to
		// work. Folded in through AccumulateCandidates, which also CAPS it: distinct
		// endpoints never dedupe, and an uncapped list is an unbounded set of datagram
		// destinations for anyone who keeps inventing fresh ones.
		std::vector<Endpoint> m_peerCandidates;
		// One extra address every publish carries - see the constructor. optional
		// rather than "host 0 means none", because 0 is a real value a malformed
		// endpoint could otherwise smuggle in as "no candidate".
		std::optional<Endpoint> m_pinnedCandidate;
		float m_elapsed = 0.0f;
		std::string m_failure;
		bool m_timedOut = false;
	};
} // namespace aether::net
