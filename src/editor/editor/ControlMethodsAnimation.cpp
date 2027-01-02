// Animation control methods: a model's clips, animation graph files, driving a running graph, and
// timelines.
#include "editor/ControlMethods.hpp"
#include "editor/ControlSchema.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "PlayState.hpp"
#include "animation/AnimationDatabase.hpp"
#include "animation/AnimationGraph.hpp"
#include "animation/ClipCatalog.hpp"
#include "animation/Timeline.hpp"
#include "editor/TimelineEditing.hpp"
#include "io/FileSystem.hpp"
#include "scene/Components.hpp"
#include "scene/SceneSerializer.hpp"
#include "scene/SceneSubsystem.hpp"
#include "scene/TimelineTargets.hpp"
#include "scene/World.hpp"
#include "scripting/Gameplay3D.hpp"
#include "utils/ServiceContainer.hpp"

namespace aether::editor
{
	using nlohmann::json;

	namespace
	{
		World* FindEntity(const json& params, MethodContext& ctx, Entity& entity)
		{
			auto* scenes = ctx.services.TryGet<SceneSubsystem>();
			entity = Entity{params.value("id", std::uint32_t{0})};
			return scenes != nullptr && scenes->GetWorld().GetRegistry().valid(World::ToEntt(entity)) ? &scenes->GetWorld() : nullptr;
		}

		// The tracks that find nothing to animate on `root` and its children.
		json MissingTracks(World& world, Entity root, const Timeline& timeline)
		{
			json missing = json::array();
			for (const Timeline::Track& track: timeline.tracks)
			{
				if (app::scene::FindTimelineTarget(world, root, track).component == nullptr && !app::scene::HasTimelineBone(world, root, track))
				{
					missing.push_back(json{{"child", track.child}, {"component", track.component}, {"field", track.field}});
				}
			}
			for (const Timeline::ClipTrack& track: timeline.clipTracks)
			{
				const auto animators = app::scene::TimelineAnimators(world, root, track.child);
				for (const Timeline::Clip& clip: track.clips)
				{
					if (animators.empty() || ClipSource(*animators.front().smc, animators.front().entity, nullptr).FindClip(clip.name) == ClipSource::kNoClip)
					{
						missing.push_back(json{{"child", track.child}, {"clip", clip.name}});
					}
				}
			}
			return missing;
		}

		// The graph's state and parameter values on one character; empty until it has run.
		json LiveGraph(const AnimationGraphComponent& component)
		{
			if (component.graph == nullptr || component.state < 0)
			{
				return json::object();
			}
			json parameters = json::object();
			for (std::size_t index = 0; index < component.graph->parameters.size(); ++index)
			{
				parameters[component.graph->parameters[index].name] = component.parameters[index];
			}
			return json{{"state", component.graph->states[static_cast<std::size_t>(component.state)].name}, {"stateTime", component.stateTime}, {"parameters", std::move(parameters)}};
		}
	} // namespace

	void AppendAnimationMethods(std::vector<ControlMethod>& methods)
	{
		methods.push_back({"animation.info",
		        "get_animation",
		        "What a 3D character can play and is playing: its clips (name and seconds), its bones (name, and the bone it hangs from) and, when it has an Animation Graph component, the graph's path and text, plus its state and parameter values once it has run. Clip names feed set_animation_graph and set_timeline, bone names set_timeline.",
		        false,
		        Obj({{"id", IntProp()}}, {"id"}),
		        [](const json& p, MethodContext& ctx) -> json
		        {
			        Entity entity;
			        World* world = FindEntity(p, ctx, entity);
			        if (world == nullptr)
			        {
				        return json{{"error", "entity not found"}};
			        }
			        json clips = json::array();
			        json bones = json::array();
			        if (const auto animator = scripting::gameplay3d::FindAnimator(*world, entity.id); animator.smc != nullptr)
			        {
				        const ClipSource source(*animator.smc, animator.entity, nullptr);
				        for (std::uint32_t clip = 0; clip < source.ClipCount(); ++clip)
				        {
					        clips.push_back(json{{"name", source.ClipName(clip)}, {"seconds", source.Duration(clip)}});
				        }
				        if (const AnimationDatabase* db = animator.smc->animDb; db != nullptr && db->IsAlive())
				        {
					        const auto skeleton = BonesOf(db->GetNodeNames(), db->GetNodeParents(), db->GetSkinJoints(), std::vector<glm::mat4>(db->GetNodeCount()), glm::mat4(1.0f));
					        for (const BonePosing::Bone& bone: skeleton)
					        {
						        bones.push_back(json{{"name", bone.name}, {"parent", bone.parent < 0 ? json(nullptr) : json(skeleton[static_cast<std::size_t>(bone.parent)].name)}});
					        }
				        }
			        }
			        json result{{"id", entity.id}, {"clips", std::move(clips)}, {"bones", std::move(bones)}};
			        if (const auto* component = world->TryGet<AnimationGraphComponent>(entity); component != nullptr && !component->graphPath.empty())
			        {
				        result["graph"] = json{{"path", component->graphPath}};
				        if (const auto text = io::FileSystem::ReadFileText(io::FileSystem::ResolveAssetPath(component->graphPath)))
				        {
					        result["graph"]["toml"] = *text;
				        }
				        result["graph"].update(LiveGraph(*component));
			        }
			        return result;
		        }});

		methods.push_back({"animation.graph_set",
		        "set_animation_graph",
		        "Write an animation graph file (.animgraph.toml), replacing it whole, and update every character and the Animation Graph window that use it, also in a running game. Nothing is written when it is not valid. The text: [graph] version = 1, entry = 'Idle'; [[parameter]] name, type ('number', 'flag' or 'trigger'), value; [[state]] name, clip, speed, loop, x, y (canvas position), speed_parameter; "
		        "[[transition]] from (omit for any state), to, fade (seconds), exit_time (1 waits for the clip's end, omit for no wait), conditions = [{ parameter = 'speed', test = '>', value = 0.1 }] with test '>' or '<' for numbers and 'on' or 'off' for the rest. States without x and y are laid out for you. Give a character the file with its Animation Graph component's 'graph' field.",
		        true,
		        Obj({{"path", json{{"type", "string"}, {"description", "such as project://animations/hero.animgraph.toml"}}}, {"toml", StrProp()}}, {"path", "toml"}),
		        [](const json& p, MethodContext& ctx) -> json
		        {
			        const std::string path = io::FileSystem::ResolveAssetPath(p.value("path", std::string{}));
			        if (!path.ends_with(".animgraph.toml"))
			        {
				        return json{{"error", "path must end in .animgraph.toml"}};
			        }
			        auto graph = AnimationGraph::Parse(p.value("toml", std::string{}));
			        if (!graph)
			        {
				        return json{{"error", graph.error().ToString()}};
			        }
			        if (graph->states.size() > 1 && std::ranges::all_of(graph->states, [](const AnimationGraph::State& state) { return state.position == glm::vec2(0.0f); }))
			        {
				        const auto columns = static_cast<std::size_t>(std::ceil(std::sqrt(static_cast<double>(graph->states.size()))));
				        for (std::size_t index = 0; index < graph->states.size(); ++index)
				        {
					        graph->states[index].position = glm::vec2(260.0f * static_cast<float>(index % columns + 1), 160.0f * static_cast<float>(index / columns));
				        }
			        }
			        if (const auto written = io::FileSystem::WriteFileText(path, graph->ToToml()); !written)
			        {
				        return json{{"error", written.error().ToString()}};
			        }
			        json result{{"path", path}, {"states", graph->states.size()}, {"transitions", graph->transitions.size()}, {"parameters", graph->parameters.size()}};
			        if (auto* scenes = ctx.services.TryGet<SceneSubsystem>())
			        {
				        PublishAnimationGraph(scenes->GetWorld(), path, std::move(*graph));
			        }
			        return result;
		        }});

		methods.push_back({"animation.set_parameter",
		        "set_animation_parameter",
		        "Set a parameter of a character's animation graph while the game runs, as a script would: a number, or 1 and 0 for a flag. 1 fires a trigger. Answers with the state and values as they are before the next frame; get_animation or a script shows what it led to. A script that sets the same parameter every frame wins.",
		        true,
		        Obj({{"id", IntProp()}, {"name", StrProp()}, {"value", NumProp()}}, {"id", "name", "value"}),
		        [](const json& p, MethodContext& ctx) -> json
		        {
			        Entity entity;
			        World* world = FindEntity(p, ctx, entity);
			        const auto* component = world != nullptr ? world->TryGet<AnimationGraphComponent>(entity) : nullptr;
			        if (component == nullptr)
			        {
				        return json{{"error", "no such entity with an Animation Graph component"}};
			        }
			        if (component->state < 0)
			        {
				        return json{{"error", "the graph is not running; play the game first"}};
			        }
			        const std::string name = p.value("name", std::string{});
			        if (scripting::gameplay3d::SetGraphParameter(*world, entity, name, p.value("value", 0.0f)) != AE_GAMEPLAY_OK)
			        {
				        return json{{"error", "the graph has no parameter '" + name + "'"}};
			        }
			        return LiveGraph(*component);
		        }});

		methods.push_back({"animation.timeline",
		        "get_timeline",
		        "The timeline of an entity with a Timeline component: its path and text, where it is (time, playing), and the tracks and clips that find nothing to animate. Start, stop or move it in a running game with set_component on the Timeline component's playing, time and speed.",
		        false,
		        Obj({{"id", IntProp()}}, {"id"}),
		        [](const json& p, MethodContext& ctx) -> json
		        {
			        Entity entity;
			        World* world = FindEntity(p, ctx, entity);
			        auto* component = world != nullptr ? world->TryGet<TimelineComponent>(entity) : nullptr;
			        if (component == nullptr)
			        {
				        return json{{"error", "no such entity with a Timeline component"}};
			        }
			        const Timeline* timeline = ResolveTimeline(*component);
			        if (timeline == nullptr)
			        {
				        return json{{"error", "the Timeline component has no file, or one that cannot be read: '" + component->path + "'"}};
			        }
			        return json{{"path", component->path}, {"toml", timeline->ToToml()}, {"time", component->time}, {"playing", component->playing}, {"missing", MissingTracks(*world, entity, *timeline)}};
		        }});

		methods.push_back({"animation.timeline_set",
		        "set_timeline",
		        "Write a timeline file (.timeline.toml), replacing it whole: keyframes for any number, switch, vector or colour field of an entity and its children, and imported animations and posed bones of the characters among them, for doors, lamps, pickups, camera moves and cutscenes. Updates whatever uses it, also in a running game and in the Timeline window. Nothing is written when it is not valid. The text: [timeline] version = 1, seconds = 2; "
		        "[[track]] child ('Hinge/Door' by entity names, omit for the entity itself), component and field (names from list_component_types; a Transform's position, euler and scale are relative to the parent), keys = [{ time = 0, value = [0, 90, 0], ease = 'smooth' }] with value a number, or 1 and 0 for a switch, and ease how it moves on to the next key: 'linear', 'smooth', "
		        "'ease-in', 'ease-out', 'overshoot', 'hold' or [x1, y1, x2, y2] as in CSS; "
		        "a track with component = 'Bone' and field = a bone name from get_animation poses a character (its child): each value is three degrees (x, y, z) that turn the bone in its own axes on top of its clips and graph, [0, 0, 0] leaving it alone; "
		        "[[clip_track]] child (the character, omit for the entity itself), clips = [{ clip = 'Walk', time = 0, seconds = 2, from = 0, speed = 1, fade_in = 0.2, fade_out = 0.2 }] with clip a name from get_animation, time its start here, seconds its length here (longer than the animation repeats it) and from its start in the animation; clips that overlap blend, and they play over the character's animation graph; [[event]] time, name, read by scripts with Animation.TryPopEvent. With id, that entity gets the file (its Timeline component is added if missing), and tracks that find nothing on it are listed.",
		        true,
		        Obj({{"path", json{{"type", "string"}, {"description", "such as project://animations/door.timeline.toml"}}}, {"toml", StrProp()}, {"id", IntProp()}}, {"path", "toml"}),
		        [](const json& p, MethodContext& ctx) -> json
		        {
			        const std::string path = p.value("path", std::string{});
			        const std::string file = io::FileSystem::ResolveAssetPath(path);
			        if (!file.ends_with(".timeline.toml"))
			        {
				        return json{{"error", "path must end in .timeline.toml"}};
			        }
			        Entity entity;
			        World* world = nullptr;
			        if (p.contains("id"))
			        {
				        world = FindEntity(p, ctx, entity);
				        if (world == nullptr)
				        {
					        return json{{"error", "entity not found"}};
				        }
			        }
			        const auto timeline = Timeline::Parse(p.value("toml", std::string{}));
			        if (!timeline)
			        {
				        return json{{"error", timeline.error().ToString()}};
			        }
			        if (const auto written = io::FileSystem::WriteFileText(file, timeline->ToToml()); !written)
			        {
				        return json{{"error", written.error().ToString()}};
			        }
			        json result{{"path", path}, {"seconds", timeline->seconds}, {"tracks", timeline->tracks.size()}, {"clipTracks", timeline->clipTracks.size()}, {"events", timeline->events.size()}};
			        if (world != nullptr)
			        {
				        AssignTimeline(ctx.services, *world, entity, path);
				        result["missing"] = MissingTracks(*world, entity, *timeline);
			        }
			        if (auto* scenes = ctx.services.TryGet<SceneSubsystem>())
			        {
				        PublishTimeline(scenes->GetWorld(), path, *timeline);
			        }
			        return result;
		        }});

		methods.push_back({"animation.pose_limb",
		        "pose_limb",
		        "Bring a character's hand or foot to a world position at a time on its timeline, bending the arm or leg, as keys on its bone tracks; or name the elbow or knee to swing it towards the position while the hand or foot stays. Saves the timeline file, which the entity must already have (set_timeline gives it one). Answers with where the bone got to, which falls short when the limb does not reach. "
		        "Bones between two keys turn from pose to pose, so give a foot that must stay put more keys. To turn any other bone, give it a track with set_timeline.",
		        true,
		        Obj({{"id", IntProp()},
		                    {"bone", json{{"type", "string"}, {"description", "a hand, foot, elbow or knee, named as in get_animation (the elbow is the lower arm, the knee the lower leg)"}}},
		                    {"position", json{{"type", "array"}, {"items", NumProp()}, {"minItems", 3}, {"maxItems", 3}}},
		                    {"time", json{{"type", "number"}, {"description", "seconds on the timeline"}}},
		                    {"child", json{{"type", "string"}, {"description", "the character, as in set_timeline, when it is a child of the entity with the timeline"}}}},
		                {"id", "bone", "position", "time"}),
		        [](const json& p, MethodContext& ctx) -> json
		        {
			        Entity entity;
			        World* world = FindEntity(p, ctx, entity);
			        auto* component = world != nullptr ? world->TryGet<TimelineComponent>(entity) : nullptr;
			        const Timeline* current = component != nullptr ? ResolveTimeline(*component) : nullptr;
			        if (current == nullptr)
			        {
				        return json{{"error", "no such entity with a timeline; give it one with set_timeline"}};
			        }
			        if (const auto* play = ctx.services.TryGet<app::PlayState>(); play != nullptr && play->GetMode() != app::PlayState::Mode::Editing)
			        {
				        return json{{"error", "limbs cannot be posed while the game runs: call engine.stop first"}};
			        }
			        const float time = p.value("time", 0.0f);
			        if (!(time >= 0.0f && time <= current->seconds))
			        {
				        return json{{"error", std::format("time must be within the timeline, 0 to {} seconds", current->seconds)}};
			        }
			        const std::string child = p.value("child", std::string{});
			        const std::string bone = p.value("bone", std::string{});
			        const auto animators = app::scene::TimelineAnimators(*world, entity, child);
			        if (animators.empty())
			        {
				        return json{{"error", "there is no character there"}};
			        }
			        const Entity character = animators.front().entity;
			        const auto at = p.at("position").get<std::vector<float>>();
			        const glm::vec3 target(at[0], at[1], at[2]);

			        Timeline timeline = *current;
			        glm::vec3 reached(0.0f);
			        std::string error;
			        {
				        // The Timeline window may be showing its own moment; it goes on with that afterwards.
				        auto& shared = world->GetRegistry().ctx();
				        std::optional<app::scene::ShownOverScene> window;
				        if (auto* shown = shared.find<app::scene::ShownOverScene>())
				        {
					        shown->swap(true);
					        window = std::move(*shown);
				        }
				        TimelinePreview preview;
				        preview.Show(*world, entity, timeline, time);
				        const auto bones = SkeletonOf(*world, character);
				        const auto turns = MoveBone(bones, bone, target, glm::vec3(world->Get<TransformComponent>(character).localToWorld[2]));
				        if (turns.empty())
				        {
					        const bool known = std::ranges::find(bones, bone, &BonePosing::Bone::name) != bones.end();
					        error = known ? "'" + bone + "' is not a hand, foot, elbow or knee joined to an arm or leg; turn it with a track in set_timeline" : "the character has no bone '" + bone + "'; get_animation lists them";
				        }
				        for (const BonePosing::Turn& turn: turns)
				        {
					        TurnBone(timeline, child, turn.bone, time, turn.turn);
				        }
				        preview.Show(*world, entity, timeline, time);
				        for (const BonePosing::Bone& moved: SkeletonOf(*world, character))
				        {
					        reached = moved.name == bone ? glm::vec3(moved.world[3]) : reached;
				        }
				        preview.Restore(*world);
				        if (window)
				        {
					        shared.insert_or_assign(std::move(*window)).swap(false);
				        }
			        }
			        if (!error.empty())
			        {
				        return json{{"error", error}};
			        }
			        const std::string path = component->path;
			        if (const auto written = io::FileSystem::WriteFileText(io::FileSystem::ResolveAssetPath(path), timeline.ToToml()); !written)
			        {
				        return json{{"error", written.error().ToString()}};
			        }
			        PublishTimeline(*world, path, std::move(timeline));
			        return json{{"path", path}, {"time", time}, {"reached", {reached.x, reached.y, reached.z}}};
		        }});
	}
} // namespace aether::editor
