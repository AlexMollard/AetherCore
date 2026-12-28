#pragma once

#include "utils/Expected.hpp"

namespace aether
{
	class RenderingModuleRegistry;

	[[nodiscard]] Expected<void> RegisterBuiltInRenderingModules(RenderingModuleRegistry& registry);
} // namespace aether
