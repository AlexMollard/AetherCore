#include "animation/Timeline.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <memory>
#include <optional>
#include <sstream>
#include <unordered_map>
#include <utility>

#include "io/FileSystem.hpp"
#include "scene/Components.hpp"
#include "scene/World.hpp"
#include "utils/Logger.hpp"
#include "utils/TomlParse.hpp"

namespace aether
{
	using namespace toml_fields;

	namespace
	{
		constexpr std::int64_t kVersion = 1;
		constexpr std::array<std::pair<std::string_view, glm::vec4>, 5> kCurveNames{{
		        {"linear", Timeline::kLinear},
		        {"smooth", Timeline::kSmooth},
		        {"ease-in", Timeline::kEaseIn},
		        {"ease-out", Timeline::kEaseOut},
		        {"overshoot", Timeline::kOvershoot},
		}};

		// One to four numbers, or one alone. Returns how many there were, or 0.
		std::int32_t Numbers(const toml::node* node, glm::vec4& out)
		{
			if (node == nullptr)
			{
				return 0;
			}
			const auto read = [](const toml::node& item, float& value)
			{
				const auto number = item.value<double>();
				value = static_cast<float>(number.value_or(0.0));
				return number.has_value() && std::isfinite(value);
			};
			const auto* array = node->as_array();
			if (array == nullptr)
			{
				return read(*node, out.x) ? 1 : 0;
			}
			if (array->empty() || array->size() > 4)
			{
				return 0;
			}
			for (std::size_t index = 0; index < array->size(); ++index)
			{
				if (!read(*array->get(index), out[static_cast<int>(index)]))
				{
					return 0;
				}
			}
			return static_cast<std::int32_t>(array->size());
		}

		[[nodiscard]] toml::array ToArray(const glm::vec4& value, const std::int32_t count)
		{
			toml::array out;
			for (std::int32_t index = 0; index < count; ++index)
			{
				out.push_back(Short(value[index]));
			}
			return out;
		}

		[[nodiscard]] bool ReadCurve(const toml::table& table, Timeline::Key& key)
		{
			const toml::node* node = table.get("ease");
			if (node == nullptr)
			{
				return true;
			}
			if (const auto name = node->value<std::string_view>())
			{
				key.hold = *name == "hold";
				const auto found = std::ranges::find(kCurveNames, *name, &std::pair<std::string_view, glm::vec4>::first);
				if (found != kCurveNames.end())
				{
					key.curve = found->second;
				}
				return key.hold || found != kCurveNames.end();
			}
			return Numbers(node, key.curve) == 4 && key.curve.x >= 0.0f && key.curve.x <= 1.0f && key.curve.z >= 0.0f && key.curve.z <= 1.0f;
		}

		std::unordered_map<std::string, std::weak_ptr<const Timeline>>& Cache()
		{
			static std::unordered_map<std::string, std::weak_ptr<const Timeline>> cache;
			return cache;
		}

		Expected<std::shared_ptr<const Timeline>> Load(const std::string& path)
		{
			if (auto cached = Cache()[path].lock())
			{
				return cached;
			}
			AE_TRY(text, io::FileSystem::ReadFileText(path));
			AE_TRY(timeline, Timeline::Parse(*text));
			auto loaded = std::make_shared<const Timeline>(std::move(*timeline));
			Cache()[path] = loaded;
			return loaded;
		}
	} // namespace

	float EvaluateCurve(const glm::vec4& curve, float x)
	{
		x = std::clamp(x, 0.0f, 1.0f);
		if ((curve.x == curve.y && curve.z == curve.w) || x == 0.0f || x == 1.0f)
		{
			return x;
		}
		const auto bezier = [](float a, float b, float t)
		{
			const float u = 1.0f - t;
			return 3.0f * u * u * t * a + 3.0f * u * t * t * b + t * t * t;
		};
		// x only grows along the curve, so halving finds it however flat it gets.
		float low = 0.0f;
		float high = 1.0f;
		for (int step = 0; step < 22; ++step)
		{
			const float middle = (low + high) * 0.5f;
			(bezier(curve.x, curve.z, middle) < x ? low : high) = middle;
		}
		return bezier(curve.y, curve.w, high);
	}

	glm::vec4 Timeline::Track::Sample(float time, bool steps) const
	{
		const auto next = std::ranges::upper_bound(keys, time, {}, &Key::time);
		if (next == keys.begin())
		{
			return keys.front().value;
		}
		const Key& key = *(next - 1);
		if (next == keys.end() || key.hold || steps)
		{
			return key.value;
		}
		return glm::mix(key.value, next->value, EvaluateCurve(key.curve, (time - key.time) / (next->time - key.time)));
	}

	std::int32_t Timeline::Track::FindKey(float time) const
	{
		const auto found = std::ranges::find_if(keys, [time](const Key& key) { return std::abs(key.time - time) <= kSameTime; });
		return found != keys.end() ? static_cast<std::int32_t>(found - keys.begin()) : -1;
	}

	std::int32_t Timeline::Track::SetKey(float time, glm::vec4 value)
	{
		value += 0.0f; // -0 reads badly in the file
		if (const std::int32_t index = FindKey(time); index >= 0)
		{
			keys[static_cast<std::size_t>(index)].value = value;
			return index;
		}
		const auto next = std::ranges::upper_bound(keys, time, {}, &Key::time);
		Key key = next != keys.begin() ? *(next - 1) : Key{};
		key.time = time;
		key.value = value;
		return static_cast<std::int32_t>(keys.insert(next, key) - keys.begin());
	}

	std::int32_t Timeline::FindTrack(std::string_view child, std::string_view component, std::string_view field) const
	{
		const auto found = std::ranges::find_if(tracks, [&](const Track& track) { return track.child == child && track.component == component && track.field == field; });
		return found != tracks.end() ? static_cast<std::int32_t>(found - tracks.begin()) : -1;
	}

	std::string Timeline::ToToml() const
	{
		toml::table root{{"timeline", toml::table{{"version", kVersion}, {"seconds", Short(seconds)}}}};
		toml::array trackList, eventList;
		for (const Track& track: tracks)
		{
			toml::array keys;
			for (const Key& key: track.keys)
			{
				toml::table row{{"time", Short(key.time)}};
				if (track.channels == 1)
				{
					row.insert("value", Short(key.value.x));
				}
				else
				{
					row.insert("value", ToArray(key.value, track.channels));
				}
				const auto named = std::ranges::find(kCurveNames, key.curve, &std::pair<std::string_view, glm::vec4>::second);
				if (key.hold)
				{
					row.insert("ease", "hold");
				}
				else if (named != kCurveNames.end())
				{
					row.insert("ease", named->first);
				}
				else
				{
					row.insert("ease", ToArray(key.curve, 4));
				}
				row.is_inline(true);
				keys.push_back(std::move(row));
			}
			toml::table table{{"component", track.component}, {"field", track.field}, {"keys", std::move(keys)}};
			if (!track.child.empty())
			{
				table.insert("child", track.child);
			}
			trackList.push_back(std::move(table));
		}
		for (const Event& event: events)
		{
			eventList.push_back(toml::table{{"time", Short(event.time)}, {"name", event.name}});
		}
		if (!trackList.empty())
		{
			root.insert("track", std::move(trackList));
		}
		if (!eventList.empty())
		{
			root.insert("event", std::move(eventList));
		}
		std::ostringstream out;
		out << root << '\n';
		return out.str();
	}

	Expected<Timeline> Timeline::Parse(std::string_view text)
	{
		AE_TRY(root, ParseTomlDocument(text));
		const auto* header = (*root)["timeline"].as_table();
		if (header == nullptr || (*header)["version"].value_or(std::int64_t{0}) != kVersion)
		{
			AE_UNEXPECTED(AetherError::Asset("Not a timeline, or one from a newer version"));
		}
		Timeline timeline;
		timeline.seconds = Number(*header, "seconds", 0.0f);
		if (timeline.seconds <= 0.0f)
		{
			AE_UNEXPECTED(AetherError::Asset("The timeline's 'seconds' must be more than 0"));
		}
		const auto readTime = [&timeline](const toml::table& table) -> std::optional<float>
		{
			const float time = Number(table, "time", -1.0f);
			return time >= 0.0f && time <= timeline.seconds ? std::optional(time) : std::nullopt;
		};
		for (const auto* table: Tables(*root, "track"))
		{
			Track track{.child = std::string(Text(*table, "child")), .component = std::string(Text(*table, "component")), .field = std::string(Text(*table, "field"))};
			const std::string label = std::format("{}{}{} {}", track.child, track.child.empty() ? "" : ": ", track.component, track.field);
			if (track.component.empty() || track.field.empty() || timeline.FindTrack(track.child, track.component, track.field) >= 0)
			{
				AE_UNEXPECTED(AetherError::Asset(std::format("The track '{}' names no component or field, or is there twice", label)));
			}
			for (const auto* row: Tables(*table, "keys"))
			{
				Key key;
				const auto time = readTime(*row);
				const std::int32_t channels = Numbers(row->get("value"), key.value);
				if (!time || channels == 0 || (!track.keys.empty() && channels != track.channels) || !ReadCurve(*row, key) || track.FindKey(*time) >= 0)
				{
					AE_UNEXPECTED(AetherError::Asset(std::format(
					        "The track '{}' has a key whose time is taken or outside the timeline, whose value is not as many numbers as the others, or whose ease is unknown", label)));
				}
				key.time = *time;
				track.channels = channels;
				track.keys.push_back(key);
			}
			if (track.keys.empty())
			{
				AE_UNEXPECTED(AetherError::Asset(std::format("The track '{}' has no keys", label)));
			}
			std::ranges::sort(track.keys, {}, &Key::time);
			timeline.tracks.push_back(std::move(track));
		}
		for (const auto* table: Tables(*root, "event"))
		{
			const auto time = readTime(*table);
			const std::string_view name = Text(*table, "name");
			if (!time || name.empty())
			{
				AE_UNEXPECTED(AetherError::Asset(std::format("The event '{}' has no name or a time outside the timeline", name)));
			}
			timeline.events.push_back({.time = *time, .name = std::string(name)});
		}
		std::ranges::stable_sort(timeline.events, {}, &Event::time);
		return timeline;
	}

	const Timeline* ResolveTimeline(TimelineComponent& component)
	{
		if (component.loadedPath != component.path)
		{
			component.loadedPath = component.path;
			component.timeline.reset();
			if (!component.path.empty())
			{
				if (auto loaded = Load(io::FileSystem::ResolveAssetPath(component.path)))
				{
					component.timeline = std::move(*loaded);
				}
				else
				{
					AE_ERROR(LogCategory::Asset, "Timeline '{}' could not be loaded: {}", component.path, loaded.error().ToString());
				}
			}
		}
		return component.timeline.get();
	}

	void PublishTimeline(World& world, std::string_view path, Timeline timeline)
	{
		const std::string resolved = io::FileSystem::ResolveAssetPath(path);
		const auto shared = std::make_shared<const Timeline>(std::move(timeline));
		Cache()[resolved] = shared;
		for (const auto entity: world.View<TimelineComponent>())
		{
			auto& component = world.Get<TimelineComponent>(World::FromEntt(entity));
			if (io::FileSystem::ResolveAssetPath(component.path) == resolved)
			{
				component.loadedPath = component.path;
				component.timeline = shared;
				component.time = std::min(component.time, shared->seconds);
			}
		}
	}

	void PlayTimeline(TimelineComponent& component)
	{
		component.started = true;
		if (std::exchange(component.playing, true))
		{
			return;
		}
		if (const Timeline* timeline = ResolveTimeline(component))
		{
			if (component.speed >= 0.0f && component.time >= timeline->seconds)
			{
				component.time = 0.0f;
			}
			else if (component.speed < 0.0f && component.time <= 0.0f)
			{
				component.time = timeline->seconds;
			}
			component.fresh = component.time == (component.speed >= 0.0f ? 0.0f : timeline->seconds);
		}
	}

	void StopTimeline(TimelineComponent& component)
	{
		component.started = true;
		component.playing = false;
	}

	void SeekTimeline(TimelineComponent& component, float time)
	{
		const Timeline* timeline = ResolveTimeline(component);
		component.time = std::clamp(std::isfinite(time) ? time : 0.0f, 0.0f, timeline != nullptr ? timeline->seconds : 0.0f);
		component.seeked = true;
	}

	bool AdvanceTimeline(TimelineComponent& component, float dt, std::vector<Timeline::Event>& passed)
	{
		const Timeline* timeline = ResolveTimeline(component);
		if (timeline == nullptr)
		{
			return false;
		}
		if (!component.started && component.playOnStart)
		{
			PlayTimeline(component);
		}
		component.started = true;
		const bool seeked = std::exchange(component.seeked, false);
		if (!component.playing)
		{
			return seeked;
		}

		// Everything after `from` up to and including `to`; backwards when it lies before.
		const auto pass = [&](float from, float to, bool withFirst)
		{
			const auto add = [&](const Timeline::Event& event)
			{
				const bool inside = from <= to ? event.time > from && event.time <= to : event.time < from && event.time >= to;
				if (inside || (withFirst && event.time == from))
				{
					passed.push_back(event);
				}
			};
			if (from <= to)
			{
				std::ranges::for_each(timeline->events, add);
			}
			else
			{
				std::for_each(timeline->events.rbegin(), timeline->events.rend(), add);
			}
		};
		const float length = timeline->seconds;
		const bool backwards = component.speed < 0.0f;
		const float start = backwards ? length : 0.0f;
		const float end = backwards ? 0.0f : length;
		const bool fresh = std::exchange(component.fresh, false);
		const float to = component.time + dt * component.speed;
		if (to >= 0.0f && to <= length && to != end)
		{
			pass(component.time, to, fresh);
			component.time = to;
			return true;
		}
		pass(component.time, end, fresh);
		if (component.loop)
		{
			// A step longer than the timeline passes its events once, not once per lap.
			float rest = std::fmod(to, length);
			rest += rest < 0.0f ? length : 0.0f;
			component.time = backwards && rest == 0.0f ? length : rest;
			pass(start, component.time, true);
		}
		else
		{
			component.time = end;
			component.playing = false;
		}
		return true;
	}
} // namespace aether
