#pragma once

#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "scene/Entity.hpp"

namespace aether::app
{
	struct LayerContext;
}

namespace aether::editor
{
	enum class AddGroup
	{
		Shapes,
		Lights,
		TwoD,
		Ui,
		Other,
	};

	// One thing the add menus can make.
	struct AddItem
	{
		const char* icon;
		std::string label;
		AddGroup group;
		std::function<Entity(app::LayerContext&)> make;
	};

	[[nodiscard]] const std::vector<AddItem>& AddItems();

	// Makes the named item, selects it and records it, so Ctrl+Z takes it away again.
	void AddToScene(app::LayerContext& context, const AddItem& item);
	void AddToScene(app::LayerContext& context, std::string_view label);

	void AddModelToScene(app::LayerContext& context, const std::string& name, const std::string& path);

	// The model files of the open project.
	void DrawModelRows(app::LayerContext& context);

	// The body of the "+" menu, inside a popup drawn with the viewportui menu rows.
	void DrawAddMenu(app::LayerContext& context);
} // namespace aether::editor
