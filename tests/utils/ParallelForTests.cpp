#include <doctest/doctest.h>

#include <atomic>
#include <stdexcept>
#include <vector>

#include "utils/ParallelFor.hpp"

using namespace aether;

TEST_CASE("ParallelFor makes every call once, and none for an empty range")
{
	std::vector<std::atomic<int>> calls(1000);
	utils::ParallelFor(calls.size(), [&](std::size_t i) { ++calls[i]; });
	for (const auto& count: calls)
	{
		REQUIRE(count == 1);
	}
	utils::ParallelFor(0, [](std::size_t) { FAIL("called"); });
}

TEST_CASE("ParallelFor hands a failure to its caller once every call has ended")
{
	std::atomic<int> running = 0;
	const auto run = [&]
	{
		utils::ParallelFor(200, [&](std::size_t i)
		{
			++running;
			const struct Leave
			{
				std::atomic<int>& running;
				~Leave() { --running; }
			} leave{running};
			if (i == 20)
			{
				throw std::runtime_error("bad file");
			}
		});
	};
	CHECK_THROWS_WITH(run(), "bad file");
	CHECK(running == 0);
}
