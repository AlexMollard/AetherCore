#include <doctest/doctest.h>

#include <array>
#include <memory>
#include <ostream>
#include <string>
#include <utility>
#include <vector>

#include "rendering/RenderingModule.hpp"
#include "rendering/RenderFramePacket.hpp"
#include "rendering/RenderingProfile.hpp"

using namespace aether;

namespace
{
	class TestRenderingModule final : public RenderingModule
	{
	public:
		TestRenderingModule(RenderingModuleDescriptor descriptor, std::vector<std::string>& events, const Expected<void> initializeResult = {})
		        : m_descriptor(descriptor), m_events(events), m_initializeResult(std::move(initializeResult))
		{
		}

		[[nodiscard]] RenderingModuleDescriptor GetDescriptor() const noexcept override
		{
			return m_descriptor;
		}

		[[nodiscard]] Expected<void> Initialize(const RenderingModuleInitContext&) override
		{
			m_events.push_back("init:" + std::string(m_descriptor.name));
			return m_initializeResult;
		}

		void Shutdown() override
		{
			m_events.push_back("shutdown:" + std::string(m_descriptor.name));
		}

		void BeginFrame(const RenderFramePacket&, std::uint32_t) override
		{
			m_events.push_back("frame:" + std::string(m_descriptor.name));
		}

		void RegisterPasses(const RenderingModulePassContext&) override
		{
			m_events.push_back("pass:" + std::string(m_descriptor.name));
		}

	private:
		RenderingModuleDescriptor m_descriptor;
		std::vector<std::string>& m_events;
		Expected<void> m_initializeResult;
	};
} // namespace

TEST_CASE("Rendering profiles have stable authoring names and reject unknown values")
{
	CHECK(std::string(ToString(RenderingProfile::Pbr)) == "pbr");
	CHECK(std::string(ToString(RenderingProfile::AnimeNpr)) == "anime_npr");
	CHECK(std::string(ToString(RenderingProfile::Sprite2D)) == "sprite_2d");
	CHECK(RenderingProfileFromString("hd2d") == RenderingProfile::Hd2D);
	CHECK(RenderingProfileFromString("custom") == RenderingProfile::Custom);
	CHECK_FALSE(RenderingProfileFromString("realistic").has_value());
}

TEST_CASE("Rendering modules initialize and frame in dependency order")
{
	constexpr std::array<RenderingModuleId, 1> animeDependencies{RenderingModuleId::Pbr3D};
	std::vector<std::string> events;
	RenderingModuleRegistry registry;
	REQUIRE(registry.Register(std::make_unique<TestRenderingModule>(
	        RenderingModuleDescriptor{
	                .id = RenderingModuleId::AnimeNpr,
	                .name = "Anime",
	                .supportedBackends = RenderingBackend::Native | RenderingBackend::Web,
	                .dependencies = animeDependencies,
	        },
	        events)));
	REQUIRE(registry.Register(std::make_unique<TestRenderingModule>(
	        RenderingModuleDescriptor{
	                .id = RenderingModuleId::Pbr3D,
	                .name = "PBR",
	                .supportedBackends = RenderingBackend::Native | RenderingBackend::Web,
	        },
	        events)));

	REQUIRE(registry.Initialize({.backend = RenderingBackend::Native}));
	CHECK(registry.IsInitialized());
	CHECK(events == std::vector<std::string>{"init:PBR", "init:Anime"});

	registry.RegisterPasses({});
	registry.BeginFrame(RenderFramePacket{}, 0);
	CHECK(events == std::vector<std::string>{"init:PBR", "init:Anime", "pass:PBR", "pass:Anime", "frame:PBR", "frame:Anime"});

	registry.Shutdown();
	CHECK(events == std::vector<std::string>{"init:PBR", "init:Anime", "pass:PBR", "pass:Anime", "frame:PBR", "frame:Anime", "shutdown:Anime", "shutdown:PBR"});
	CHECK_FALSE(registry.IsInitialized());
}

TEST_CASE("Rendering modules reject duplicate ids and unsupported backends")
{
	std::vector<std::string> events;
	RenderingModuleRegistry registry;
	REQUIRE(registry.Register(std::make_unique<TestRenderingModule>(
	        RenderingModuleDescriptor{
	                .id = RenderingModuleId::Pbr3D,
	                .name = "PBR",
	                .supportedBackends = RenderingBackend::Native,
	        },
	        events)));
	CHECK_FALSE(registry.Register(std::make_unique<TestRenderingModule>(
	        RenderingModuleDescriptor{
	                .id = RenderingModuleId::Pbr3D,
	                .name = "Duplicate",
	                .supportedBackends = RenderingBackend::Native,
	        },
	        events)));

	const Expected<void> initialized = registry.Initialize({.backend = RenderingBackend::Web});
	REQUIRE_FALSE(initialized.has_value());
	CHECK(initialized.error().category == LogCategory::Render);
	CHECK(events.empty());
}

TEST_CASE("Rendering modules report missing dependencies and cycles")
{
	SUBCASE("missing")
	{
		constexpr std::array<RenderingModuleId, 1> dependencies{RenderingModuleId::Sprite2D};
		std::vector<std::string> events;
		RenderingModuleRegistry registry;
		REQUIRE(registry.Register(std::make_unique<TestRenderingModule>(
		        RenderingModuleDescriptor{
		                .id = RenderingModuleId::Pbr3D,
		                .name = "PBR",
		                .supportedBackends = RenderingBackend::Native,
		                .dependencies = dependencies,
		        },
		        events)));
		CHECK_FALSE(registry.Initialize({}));
		CHECK(events.empty());
	}

	SUBCASE("cycle")
	{
		constexpr std::array<RenderingModuleId, 1> pbrDependencies{RenderingModuleId::Sprite2D};
		constexpr std::array<RenderingModuleId, 1> spriteDependencies{RenderingModuleId::Pbr3D};
		std::vector<std::string> events;
		RenderingModuleRegistry registry;
		REQUIRE(registry.Register(std::make_unique<TestRenderingModule>(
		        RenderingModuleDescriptor{
		                .id = RenderingModuleId::Pbr3D,
		                .name = "PBR",
		                .supportedBackends = RenderingBackend::Native,
		                .dependencies = pbrDependencies,
		        },
		        events)));
		REQUIRE(registry.Register(std::make_unique<TestRenderingModule>(
		        RenderingModuleDescriptor{
		                .id = RenderingModuleId::Sprite2D,
		                .name = "Sprite",
		                .supportedBackends = RenderingBackend::Native,
		                .dependencies = spriteDependencies,
		        },
		        events)));
		CHECK_FALSE(registry.Initialize({}));
		CHECK(events.empty());
	}
}
