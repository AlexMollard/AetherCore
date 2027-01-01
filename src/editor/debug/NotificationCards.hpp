#pragma once

#include <cstddef>

#include <imgui.h>

namespace aether::app
{
	struct LayerContext;
}

namespace aether::editor
{
	// The cards in the bottom right corner, above `bottomInset`.
	void DrawNotificationCards(app::LayerContext& context, float bottomInset);

	// The list behind the bell, opened as the popup `id` with its bottom right corner at `corner`.
	// Returns whether it is open.
	bool DrawNotificationHistory(app::LayerContext& context, const char* id, ImVec2 corner);

	// Offers to undo the delete just recorded, when more than one entity went with it.
	void NotifyDeleted(const app::LayerContext& context, std::size_t count);
} // namespace aether::editor
