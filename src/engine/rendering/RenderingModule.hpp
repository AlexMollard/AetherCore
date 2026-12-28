#pragma once

#include <cstdint>
#include <memory>
#include <span>
#include <string_view>
#include <vector>

#include "RuntimeProfile.hpp"
#include "gpu/GpuTypes.hpp"
#include "rendering/RenderGraphTypes.hpp"
#include "utils/Expected.hpp"

namespace aether
{
	struct RenderFramePacket;
	class RenderGraph;
	class RenderQueue;
	class RenderingSubsystem;
	class ServiceContainer;
	class BindlessManager;

	enum class RenderingModuleId : std::uint8_t
	{
		Pbr3D,
		Sprite2D,
		AnimeNpr,
	};

	enum class RenderingBackend : std::uint8_t
	{
		None = 0,
		Native = 1u << 0u,
		Web = 1u << 1u,
	};

	[[nodiscard]] constexpr RenderingBackend operator|(RenderingBackend lhs, RenderingBackend rhs) noexcept
	{
		return static_cast<RenderingBackend>(static_cast<std::uint8_t>(lhs) | static_cast<std::uint8_t>(rhs));
	}

	[[nodiscard]] constexpr bool SupportsRenderingBackend(RenderingBackend supported, RenderingBackend required) noexcept
	{
		return (static_cast<std::uint8_t>(supported) & static_cast<std::uint8_t>(required)) != 0;
	}

	struct RenderingModuleDescriptor
	{
		RenderingModuleId id;
		std::string_view name;
		RenderingBackend supportedBackends = RenderingBackend::None;
		std::span<const RenderingModuleId> dependencies{};
	};

	struct RenderingModuleInitContext
	{
		ServiceContainer* services = nullptr;
		RenderingSubsystem* subsystem = nullptr;
		RuntimeProfile runtimeProfile = RuntimeProfile::Full;
		RenderingBackend backend = RenderingBackend::Native;
	};

	struct RenderingModulePassContext
	{
		RenderGraph* graph = nullptr;
		RenderQueue* queue = nullptr;
		RenderingSubsystem* subsystem = nullptr;
		BindlessManager* bindless = nullptr;
		RGImage sceneColor{};
		gpu::Extent2D sceneExtent{};
	};

	class RenderingModule
	{
	public:
		virtual ~RenderingModule() = default;

		[[nodiscard]] virtual RenderingModuleDescriptor GetDescriptor() const noexcept = 0;

		[[nodiscard]] virtual Expected<void> Initialize(const RenderingModuleInitContext&)
		{
			return {};
		}

		virtual void Shutdown()
		{
		}

		virtual void ExtractFrame(RenderFramePacket&, std::uint32_t)
		{
		}

		virtual void BeginFrame(const RenderFramePacket&, std::uint32_t)
		{
		}

		virtual void RegisterPasses(const RenderingModulePassContext&)
		{
		}
	};

	class RenderingModuleRegistry
	{
	public:
		RenderingModuleRegistry() = default;
		~RenderingModuleRegistry();

		RenderingModuleRegistry(const RenderingModuleRegistry&) = delete;
		RenderingModuleRegistry& operator=(const RenderingModuleRegistry&) = delete;

		[[nodiscard]] Expected<void> Register(std::unique_ptr<RenderingModule> module);
		[[nodiscard]] Expected<void> Initialize(const RenderingModuleInitContext& context);
		void Shutdown();
		void ExtractFrame(RenderFramePacket& packet, std::uint32_t frameSlot);
		void BeginFrame(const RenderFramePacket& packet, std::uint32_t frameSlot);
		void RegisterPasses(const RenderingModulePassContext& context);

		[[nodiscard]] RenderingModule* Find(RenderingModuleId id) noexcept;
		[[nodiscard]] const RenderingModule* Find(RenderingModuleId id) const noexcept;
		[[nodiscard]] std::size_t Size() const noexcept
		{
			return m_modules.size();
		}
		[[nodiscard]] bool IsInitialized() const noexcept
		{
			return m_initialized;
		}

	private:
		[[nodiscard]] Expected<void> InitializeModule(std::size_t index, const RenderingModuleInitContext& context, std::vector<std::uint8_t>& visitState);

		std::vector<std::unique_ptr<RenderingModule>> m_modules;
		std::vector<std::size_t> m_initializeOrder;
		bool m_initialized = false;
	};
} // namespace aether
