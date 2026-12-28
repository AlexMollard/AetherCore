#include "rendering/BuiltInRenderingModules.hpp"

#include <array>
#include <memory>
#include <string_view>

#include "material/MaterialRegistry.hpp"
#include "rendering/AnimeMaterialBuffer.hpp"
#include "rendering/RenderingModule.hpp"
#include "rendering/RenderingSubsystem.hpp"
#include "rendering/RenderFramePacket.hpp"
#include "utils/ServiceContainer.hpp"

namespace aether
{
	namespace
	{
		class PbrRenderingModule final : public RenderingModule
		{
		public:
			[[nodiscard]] RenderingModuleDescriptor GetDescriptor() const noexcept override
			{
				return {
				        .id = RenderingModuleId::Pbr3D,
				        .name = "PBR 3D",
				        .supportedBackends = RenderingBackend::Native,
				};
			}
		};

		class Sprite2DRenderingModule final : public RenderingModule
		{
		public:
			[[nodiscard]] RenderingModuleDescriptor GetDescriptor() const noexcept override
			{
				return {
				        .id = RenderingModuleId::Sprite2D,
				        .name = "Sprite 2D",
				        .supportedBackends = RenderingBackend::Native,
				};
			}

			Expected<void> Initialize(const RenderingModuleInitContext& context) override
			{
				m_subsystem = context.subsystem;
				if (m_subsystem == nullptr)
				{
					AE_UNEXPECTED(AetherError::Engine("Sprite 2D rendering module requires a rendering subsystem."));
				}
				return {};
			}

			void BeginFrame(const RenderFramePacket& packet, const std::uint32_t frameSlot) override
			{
				m_subsystem->GetRenderer2D().BeginFrame(packet.render2D, frameSlot);
			}

			void RegisterPasses(const RenderingModulePassContext& context) override
			{
				if (m_subsystem == nullptr || context.graph == nullptr || context.bindless == nullptr)
				{
					return;
				}
				m_subsystem->GetRenderer2D().RegisterPass(*context.graph, context.sceneColor, context.sceneExtent, *context.bindless);
			}

		private:
			RenderingSubsystem* m_subsystem = nullptr;
		};

		class AnimeRenderingModule final : public RenderingModule
		{
		public:
			[[nodiscard]] RenderingModuleDescriptor GetDescriptor() const noexcept override
			{
				static constexpr std::array<RenderingModuleId, 1> kDependencies{RenderingModuleId::Pbr3D};
				return {
				        .id = RenderingModuleId::AnimeNpr,
				        .name = "Anime NPR",
				        .supportedBackends = RenderingBackend::Native,
				        .dependencies = kDependencies,
				};
			}

			Expected<void> Initialize(const RenderingModuleInitContext& context) override
			{
				if (context.subsystem == nullptr || context.services == nullptr)
				{
					AE_UNEXPECTED(AetherError::Engine("Anime rendering module requires rendering and service contexts."));
				}
				m_subsystem = context.subsystem;
				m_materials = &context.services->Get<MaterialRegistry>();
				return {};
			}

			void Shutdown() override
			{
				m_buffer.Shutdown();
				m_materials = nullptr;
				m_subsystem = nullptr;
			}

			void ExtractFrame(RenderFramePacket& packet, const std::uint32_t frameSlot) override
			{
				packet.renderAnimeMaterials.entries.clear();
				std::array<bool, MaterialBuffer::kMaxMaterials> visited{};
				auto collect = [this, &packet, &visited, frameSlot](RenderQueue& queue)
				{
					queue.ForEachPendingDraw(frameSlot, [this, &packet, &visited](const DrawCommand& draw)
					        {
						        if (draw.materialIndex >= visited.size() || visited[draw.materialIndex])
						        {
							        return;
						        }
						        AnimeMaterialSettings settings;
						        if (!m_materials->TryGetAnimeMaterial(draw.materialIndex, settings))
						        {
							        return;
						        }
						        visited[draw.materialIndex] = true;
						        packet.renderAnimeMaterials.entries.push_back({
						                .materialIndex = draw.materialIndex,
						                .material = PackAnimeMaterial(settings),
						        });
					        });
				};
				m_subsystem->ForEachRenderQueue([&collect](RenderQueue& queue) { collect(queue); });
			}

			void BeginFrame(const RenderFramePacket& packet, const std::uint32_t frameSlot) override
			{
				const gpu::DeviceAddress address = m_buffer.Write(frameSlot, packet.renderAnimeMaterials);
				m_subsystem->ForEachRenderQueue([address](RenderQueue& queue) { queue.SetModuleDataAddress(address); });
			}

		private:
			RenderingSubsystem* m_subsystem = nullptr;
			MaterialRegistry* m_materials = nullptr;
			AnimeMaterialBuffer m_buffer;
		};
	} // namespace

	Expected<void> RegisterBuiltInRenderingModules(RenderingModuleRegistry& registry)
	{
		AE_TRY_VOID(registry.Register(std::make_unique<PbrRenderingModule>()));
		AE_TRY_VOID(registry.Register(std::make_unique<Sprite2DRenderingModule>()));
		AE_TRY_VOID(registry.Register(std::make_unique<AnimeRenderingModule>()));
		return {};
	}
} // namespace aether
