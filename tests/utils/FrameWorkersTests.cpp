#include <doctest/doctest.h>

#include <cstddef>
#include <stdexcept>
#include <vector>

#include "utils/FrameWorkers.hpp"

TEST_CASE("Frame workers do every item exactly once, frame after frame")
{
	aether::utils::FrameWorkers workers;
	for (std::size_t frame = 0; frame < 2000; ++frame)
	{
		std::vector<int> done(frame % 97);
		workers.Run(done.size(), [&done](std::size_t i) { ++done[i]; });
		REQUIRE(done == std::vector<int>(done.size(), 1));
	}
}

TEST_CASE("Frame workers pass an exception on and keep working after it")
{
	aether::utils::FrameWorkers workers;
	for (const std::size_t count: {std::size_t{1}, std::size_t{50}})
	{
		CHECK_THROWS_AS(workers.Run(count, [](std::size_t) { throw std::runtime_error("item"); }), std::runtime_error);
		std::vector<int> done(count);
		workers.Run(count, [&done](std::size_t i) { ++done[i]; });
		CHECK(done == std::vector<int>(count, 1));
	}
}
