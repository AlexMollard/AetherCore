#include <doctest/doctest.h>

#include "launcher/LauncherUpdater.hpp"

using aether::app::launcher::UpdateMayChangeProjects;

TEST_CASE("Only a new minor or major version warns that projects may change")
{
	CHECK_FALSE(UpdateMayChangeProjects("0.3.0", "0.3.1"));
	CHECK_FALSE(UpdateMayChangeProjects("0.3.9", "0.3.10"));
	CHECK(UpdateMayChangeProjects("0.3.1", "0.4.0"));
	CHECK(UpdateMayChangeProjects("0.3.0", "0.30.0"));
	CHECK(UpdateMayChangeProjects("0.9.2", "1.9.2"));
}
