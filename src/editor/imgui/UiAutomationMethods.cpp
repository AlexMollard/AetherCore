#include "imgui/UiAutomationMethods.hpp"

#include <chrono>
#include <functional>
#include <optional>
#include <string>
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cctype>
#include <unordered_map>

#include <imgui.h>
#include <imgui_internal.h>
#include <nlohmann/json.hpp>

#include "imgui/UiAutomation.hpp"

namespace aether::editor
{
	namespace
	{
		using nlohmann::json;

		json Obj(json properties = json::object(), const std::vector<std::string>& required = {})
		{
			json schema{{"type", "object"}, {"properties", std::move(properties)}};
			if (!required.empty())
			{
				schema["required"] = required;
			}
			return schema;
		}

		json StrProp() { return json{{"type", "string"}}; }
		json NumProp() { return json{{"type", "number"}}; }
		json BoolProp() { return json{{"type", "boolean"}}; }

		// Resolve a target to a screen-space centre: explicit {x,y}, else {window,label}.
		// A disabled widget is refused unless the caller only wants to hover it: ImGui drops the
		// click without a word, which reads as success.
		bool ResolveTarget(const json& p, float& cx, float& cy, std::string& err, bool allowDisabled = false)
		{
			if (p.contains("x") && p.contains("y"))
			{
				cx = p.value("x", 0.0f);
				cy = p.value("y", 0.0f);
				return true;
			}
			const std::string label = p.value("label", std::string{});
			if (label.empty())
			{
				err = "provide either {x,y} or {window,label}";
				return false;
			}
			const std::string window = p.value("window", std::string{});
			const auto item = app::UiAutomation::Get().FindItem(window, label, err);
			if (!item.has_value())
			{
				return false;
			}
			if (item->disabled && !allowDisabled)
			{
				err = "'" + item->label + "' in '" + item->window + "' is disabled, so nothing would happen. While a game plays and owns the input (info.gameOwnsInput), most panels are disabled: call engine.pause or engine.stop first";
				return false;
			}
			cx = item->x + item->w * 0.5f;
			cy = item->y + item->h * 0.5f;
			return true;
		}

		// Reply once the queued input has played and ImGui has drawn its effect, so the
		// caller's next query or screenshot sees it.
		std::function<std::optional<json>()> ReplyWhenPlayed(json reply)
		{
			return [reply = std::move(reply), settle = 3, deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10)]() mutable -> std::optional<json>
			{
				if (std::chrono::steady_clock::now() >= deadline)
				{
					reply["status"] = "queued";
					return reply;
				}
				if (app::UiAutomation::Get().Input().Busy() || settle-- > 0)
				{
					return std::nullopt;
				}
				reply["status"] = "done";
				return reply;
			};
		}

		int KeyFromName(const std::string& name)
		{
			static const std::unordered_map<std::string, int> kMap{
			        {"enter", ImGuiKey_Enter}, {"escape", ImGuiKey_Escape}, {"tab", ImGuiKey_Tab}, {"backspace", ImGuiKey_Backspace}, {"delete", ImGuiKey_Delete}, {"space", ImGuiKey_Space}, {"left", ImGuiKey_LeftArrow}, {"right", ImGuiKey_RightArrow}, {"up", ImGuiKey_UpArrow}, {"down", ImGuiKey_DownArrow}, {"home", ImGuiKey_Home}, {"end", ImGuiKey_End}};
			const auto it = kMap.find(name);
			if (it != kMap.end())
			{
				return it->second;
			}
			// Function keys, which several editor shortcuts use (F2 to rename, F5 to play) and
			// which no test could reach while the table held only the named editing keys.
			if (name.size() >= 2 && (name[0] == 'f' || name[0] == 'F'))
			{
				const std::string digits = name.substr(1);
				if (std::all_of(digits.begin(), digits.end(), [](unsigned char c) { return std::isdigit(c) != 0; }))
				{
					const int index = std::atoi(digits.c_str());
					if (index >= 1 && index <= 12)
					{
						return ImGuiKey_F1 + (index - 1);
					}
				}
			}

			// Single letters and digits, so an editor shortcut can be named the way it is
			// written down: ctrl+z, ctrl+shift+s, and so on.
			if (name.size() == 1)
			{
				const char c = static_cast<char>(std::tolower(static_cast<unsigned char>(name[0])));
				if (c >= 'a' && c <= 'z')
				{
					return ImGuiKey_A + (c - 'a');
				}
				if (c >= '0' && c <= '9')
				{
					return ImGuiKey_0 + (c - '0');
				}
			}
			return 0;
		}
	} // namespace

	void AppendUiAutomationMethods(std::vector<ControlMethod>& methods)
	{
		methods.push_back({"ui.query",
		        "ui_query",
		        "List on-screen editor widgets from the last frame: 'name' (what a person would call it, such as a field's label or a row's text), window and screen rect, plus ImGui's raw 'label' where that says more. Pass any of these names to ui_click. The states hovered, active, disabled, clipped and clippedHorizontally appear only when true: clippedHorizontally means drawn past the side of its panel, while plain clipped also covers rows at the edge of a scrolling list, which is ordinary. Narrow it with the 'window' and 'label' filters (contains; label looks at names too), because a full editor lists hundreds. Rects are in desktop space: a pixel (px, py) of the full-size screenshot is the point (viewport.x + px, viewport.y + py). 'unnamed' counts widgets left out for having no name at all, mostly splitters and scrollbars; includeUnnamed:true lists them, to be driven by {x, y}. What is scrolled out of view is not listed, so a missing name may only need ui_scroll.",
		        false,
		        Obj({{"window", StrProp()}, {"label", StrProp()}, {"includeUnnamed", BoolProp()}}),
		        [](const json& params, MethodContext&) -> json
		        {
			        const std::string winFilter = params.value("window", std::string{});
			        const std::string labelFilter = params.value("label", std::string{});
			        const ImGuiContext* g = ImGui::GetCurrentContext();
			        const bool includeUnnamed = params.value("includeUnnamed", false);
			        int unnamed = 0;
			        json items = json::array();
			        for (const app::UiItem& item: app::UiAutomation::Get().Snapshot())
			        {
				        if (!winFilter.empty() && item.window.find(winFilter) == std::string::npos)
				        {
					        continue;
				        }
				        if (!labelFilter.empty() && item.label.find(labelFilter) == std::string::npos && item.name.find(labelFilter) == std::string::npos)
				        {
					        continue;
				        }
				        if (item.name.empty() && !includeUnnamed)
				        {
					        ++unnamed;
					        continue;
				        }
				        json entry{{"name", item.name}, {"window", item.window}, {"x", std::lround(item.x)}, {"y", std::lround(item.y)}, {"w", std::lround(item.w)}, {"h", std::lround(item.h)}};
				        if (item.label != item.name)
				        {
					        entry["label"] = item.label;
				        }
				        const auto flag = [&entry](const char* name, const bool set)
				        {
					        if (set)
					        {
						        entry[name] = true;
					        }
				        };
				        flag("hovered", g != nullptr && g->HoveredId == item.id);
				        flag("active", g != nullptr && g->ActiveId == item.id);
				        flag("clipped", item.clipped);
				        flag("clippedHorizontally", item.clippedHorizontally);
				        flag("disabled", item.disabled);
				        items.push_back(std::move(entry));
			        }
			        const ImGuiViewport* view = ImGui::GetMainViewport();
			        return json{{"items", std::move(items)}, {"unnamed", unnamed}, {"viewport", json{{"x", view->Pos.x}, {"y", view->Pos.y}, {"w", view->Size.x}, {"h", view->Size.y}}}};
		        }});

		methods.push_back({"ui.click",
		        "ui_click",
		        "Click a widget by {window,label} or a raw {x,y} screen point (ui.query's space, not screenshot pixels). Optional 'button' ('left'|'right'), 'double', and 'ctrl'/'shift'/'alt' held for the click (multi-select and range-select). Replies once the click has played and its effect is drawn, so the next query or screenshot shows it. A disabled widget is refused.",
		        true,
		        Obj({{"x", NumProp()}, {"y", NumProp()}, {"window", StrProp()}, {"label", StrProp()}, {"button", StrProp()}, {"double", BoolProp()},
		                {"ctrl", BoolProp()}, {"shift", BoolProp()}, {"alt", BoolProp()}}),
		        [](const json& params, MethodContext& ctx) -> json
		        {
			        float cx = 0.0f;
			        float cy = 0.0f;
			        std::string err;
			        if (!ResolveTarget(params, cx, cy, err))
			        {
				        return json{{"error", err}};
			        }
			        const int button = params.value("button", std::string{"left"}) == "right" ? 1 : 0;
			        app::UiAutomation::Get().Input().QueueClick(cx, cy, button, params.value("double", false), params.value("ctrl", false), params.value("shift", false), params.value("alt", false));
			        ctx.later = ReplyWhenPlayed(json{{"target", json{{"x", cx}, {"y", cy}}}});
			        return {};
		        }});

		methods.push_back({"ui.drag",
		        "ui_drag",
		        "Press at one widget or point and release at another: {from_window,from_label} or {from_x,from_y} to {to_window,to_label} or {to_x,to_y}. This is how a node-graph link or any drag-and-drop is made. hold_frames keeps the button down at the destination longer, for dwell-triggered behaviour. Replies once the drag has played and its effect is drawn.",
		        true,
		        Obj({{"from_x", NumProp()}, {"from_y", NumProp()}, {"from_window", StrProp()}, {"from_label", StrProp()},
		                {"to_x", NumProp()}, {"to_y", NumProp()}, {"to_window", StrProp()}, {"to_label", StrProp()}, {"button", StrProp()},
		                {"hold_frames", NumProp()}}),
		        [](const json& params, MethodContext& ctx) -> json
		        {
			        // Both ends go through the same resolver as ui_click, by renaming the
			        // prefixed keys onto the ones it expects.
			        const auto endpoint = [&](const char* prefix, float& x, float& y, std::string& err)
			        {
				        json one;
				        const std::string p(prefix);
				        if (params.contains(p + "x")) { one["x"] = params[p + "x"]; }
				        if (params.contains(p + "y")) { one["y"] = params[p + "y"]; }
				        if (params.contains(p + "window")) { one["window"] = params[p + "window"]; }
				        if (params.contains(p + "label")) { one["label"] = params[p + "label"]; }
				        return ResolveTarget(one, x, y, err);
			        };

			        float fromX = 0.0f;
			        float fromY = 0.0f;
			        float toX = 0.0f;
			        float toY = 0.0f;
			        std::string err;
			        if (!endpoint("from_", fromX, fromY, err))
			        {
				        return json{{"error", "drag start: " + err}};
			        }
			        if (!endpoint("to_", toX, toY, err))
			        {
				        return json{{"error", "drag end: " + err}};
			        }
			        const int button = params.value("button", std::string{"left"}) == "right" ? 1 : 0;
			        const int holdFrames = params.value("hold_frames", 0);
			        app::UiAutomation::Get().Input().QueueDrag(fromX, fromY, toX, toY, button, holdFrames);
			        ctx.later = ReplyWhenPlayed(json{{"from", json{{"x", fromX}, {"y", fromY}}}, {"to", json{{"x", toX}, {"y", toY}}}});
			        return {};
		        }});

		methods.push_back({"ui.hover",
		        "ui_hover",
		        "Hold the mouse over a widget ({window,label}) or {x,y}. Reveals hover-only UI (tooltips, hover buttons) and sets up a subsequent ui_click on a context-menu item. Held until the next action.",
		        true,
		        Obj({{"x", NumProp()}, {"y", NumProp()}, {"window", StrProp()}, {"label", StrProp()}}),
		        [](const json& params, MethodContext& ctx) -> json
		        {
			        float cx = 0.0f;
			        float cy = 0.0f;
			        std::string err;
			        if (!ResolveTarget(params, cx, cy, err, true))
			        {
				        return json{{"error", err}};
			        }
			        app::UiAutomation::Get().Input().QueueHover(cx, cy);
			        ctx.later = ReplyWhenPlayed(json{{"target", json{{"x", cx}, {"y", cy}}}});
			        return {};
		        }});

		methods.push_back({"ui.input_text",
		        "ui_input_text",
		        "Type into a text or number field ({window,label} or {x,y}), replacing what it holds with 'text'. Follow with ui_key enter to commit it. Refused if the widget takes no text.",
		        true,
		        Obj({{"x", NumProp()}, {"y", NumProp()}, {"window", StrProp()}, {"label", StrProp()}, {"text", StrProp()}}, {"text"}),
		        [](const json& params, MethodContext& ctx) -> json
		        {
			        float cx = 0.0f;
			        float cy = 0.0f;
			        std::string err;
			        if (!ResolveTarget(params, cx, cy, err))
			        {
				        return json{{"error", err}};
			        }
			        app::UiAutomation& a = app::UiAutomation::Get();
			        // Ctrl is what opens a number field for typing. A text field takes it as a plain click.
			        a.Input().QueueClick(cx, cy, 0, false, /*ctrl=*/true);
			        a.Input().QueueText(params.value("text", std::string{}));
			        ctx.later = [played = ReplyWhenPlayed(json::object())]() -> std::optional<json>
			        {
				        std::optional<json> reply = played();
				        if (reply && !ImGui::GetIO().WantTextInput)
				        {
					        return json{{"error", "that widget takes no text, so nothing was typed"}};
				        }
				        return reply;
			        };
			        return {};
		        }});

		methods.push_back({"ui.key",
		        "ui_key",
		        "Press a key, optionally with modifiers: enter, escape, tab, backspace, delete, space, left, right, up, down, home, end, f1-f12, or any single letter or digit. Set ctrl/shift/alt to send an editor shortcut such as ctrl+z.",
		        true,
		        Obj({{"key", StrProp()}, {"ctrl", json{{"type", "boolean"}}}, {"shift", json{{"type", "boolean"}}}, {"alt", json{{"type", "boolean"}}}}, {"key"}),
		        [](const json& params, MethodContext& ctx) -> json
		        {
			        const std::string name = params.value("key", std::string{});
			        const int key = KeyFromName(name);
			        if (key == 0)
			        {
				        return json{{"error", "unknown key '" + name + "'"}};
			        }
			        const bool ctrl = params.value("ctrl", false);
			        const bool shift = params.value("shift", false);
			        const bool alt = params.value("alt", false);
			        app::UiAutomation::Get().Input().QueueKeyChord(key, ctrl, shift, alt);
			        ctx.later = ReplyWhenPlayed(json{{"key", name}, {"ctrl", ctrl}, {"shift", shift}, {"alt", alt}});
			        return {};
		        }});

		methods.push_back({"ui.scroll",
		        "ui_scroll",
		        "Scroll a window's contents so off-screen widgets become visible to ui_query and ui_click. "
		        "Pass {window} plus 'dy'/'dx' pixel deltas, or 'to' as 'top' or 'bottom'. imgui does not report "
		        "a label for a widget scrolled out of view, so a control missing from ui_query may simply need "
		        "scrolling to. Names come from ui_query's 'window' field, child windows included. "
		        "Returns the resulting scroll and its maximum so a caller can tell when it has reached the end.",
		        true,
		        Obj({{"window", StrProp()},
		                {"dx", json{{"type", "number"}}},
		                {"dy", json{{"type", "number"}}},
		                {"to", StrProp()}},
		                {"window"}),
		        [](const json& params, MethodContext& ctx) -> json
		        {
			        const std::string name = params.value("window", std::string{});
			        ImGuiWindow* window = ImGui::FindWindowByName(name.c_str());
			        if (window == nullptr)
			        {
				        return json{{"error", "no window named '" + name + "' (names come from ui_query's 'window' field)"}};
			        }

			        const std::string to = params.value("to", std::string{});
			        if (!to.empty() && to != "top" && to != "bottom")
			        {
				        return json{{"error", "'to' must be 'top' or 'bottom', got '" + to + "'"}};
			        }

			        // Clamped here rather than left to imgui so the reported target is the
			        // position a follow-up query will actually see.
			        float targetX = window->Scroll.x;
			        float targetY = window->Scroll.y;
			        if (to == "top")
			        {
				        targetY = 0.0f;
			        }
			        else if (to == "bottom")
			        {
				        targetY = window->ScrollMax.y;
			        }
			        else
			        {
				        targetX = std::clamp(targetX + params.value("dx", 0.0f), 0.0f, window->ScrollMax.x);
				        targetY = std::clamp(targetY + params.value("dy", 0.0f), 0.0f, window->ScrollMax.y);
			        }
			        ImGui::SetScrollX(window, targetX);
			        ImGui::SetScrollY(window, targetY);

			        // imgui applies a scroll target on the window's next Begin.
			        ctx.later = ReplyWhenPlayed(json{{"window", name},
			                {"scrollX", targetX},
			                {"scrollY", targetY},
			                {"scrollMaxX", window->ScrollMax.x},
			                {"scrollMaxY", window->ScrollMax.y}});
			        return {};
		        }});
	}
} // namespace aether::editor
