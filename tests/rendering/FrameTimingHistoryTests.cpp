#include <doctest/doctest.h>

#include "gpu/FrameTimingHistory.hpp"

using namespace aether::gpu;

TEST_CASE("Frame timing history preserves chronological bounded samples without draining")
{
	FrameTimingHistory<3> history;
	CHECK(history.Size() == 0);
	CHECK(history.Total() == 0);
	CHECK(history.Overwritten() == 0);
	for (unsigned index = 0; index < 5; ++index)
	{
		FrameTimingSample sample;
		sample.rafTimeMs = index;
		sample.tickCount = index + 1;
		sample.outcome = index % 2 ? FrameSubmissionOutcome::Accepted : FrameSubmissionOutcome::Backpressure;
		history.Record(sample);
	}
	REQUIRE(history.Size() == 3);
	CHECK(history.Total() == 5);
	CHECK(history.Overwritten() == 2);
	CHECK(history.At(0).rafTimeMs == 2);
	CHECK(history.At(2).rafTimeMs == 4);
	CHECK(history.At(0).tickCount == 3);
	CHECK(history.Count(FrameSubmissionOutcome::Accepted) == 2);
	CHECK(history.Count(FrameSubmissionOutcome::Backpressure) == 3);
	CHECK(history.Size() == 3);
	CHECK(history.At(0).rafTimeMs == 2);
}

TEST_CASE("Frame timing outcomes distinguish unavailable scenes, rejected draws and full slots")
{
	FrameTimingHistory<2> history;
	for (auto outcome : {FrameSubmissionOutcome::Inactive, FrameSubmissionOutcome::NotReady, FrameSubmissionOutcome::Backpressure, FrameSubmissionOutcome::Rejected, FrameSubmissionOutcome::Accepted})
	{
		FrameTimingSample sample;
		sample.outcome = outcome;
		history.Record(sample);
		CHECK(history.Count(outcome) == 1);
	}
	CHECK(history.Total() == 5);
	CHECK(history.Overwritten() == 3);
	CHECK(history.At(0).outcome == FrameSubmissionOutcome::Rejected);
	CHECK(history.At(1).outcome == FrameSubmissionOutcome::Accepted);
}
