#include "rendering/RenderingModule.hpp"

#include <format>
#include <utility>

namespace
{
	aether::AetherError RenderError(const std::string_view message)
	{
		return {.category = aether::LogCategory::Render, .message = std::string(message)};
	}
} // namespace

namespace aether
{
	RenderingModuleRegistry::~RenderingModuleRegistry()
	{
		Shutdown();
	}

	Expected<void> RenderingModuleRegistry::Register(std::unique_ptr<RenderingModule> module)
	{
		if (m_initialized)
		{
			AE_UNEXPECTED(RenderError("Cannot register a rendering module after initialization."));
		}
		if (module == nullptr)
		{
			AE_UNEXPECTED(RenderError("Cannot register a null rendering module."));
		}

		const RenderingModuleDescriptor descriptor = module->GetDescriptor();
		if (Find(descriptor.id) != nullptr)
		{
			AE_UNEXPECTED(RenderError(std::format("Rendering module '{}' is already registered.", descriptor.name)));
		}
		m_modules.push_back(std::move(module));
		return {};
	}

	Expected<void> RenderingModuleRegistry::Initialize(const RenderingModuleInitContext& context)
	{
		if (m_initialized)
		{
			AE_UNEXPECTED(RenderError("Rendering modules are already initialized."));
		}
		m_initializeOrder.clear();
		std::vector<std::uint8_t> visitState(m_modules.size());
		for (std::size_t index = 0; index < m_modules.size(); ++index)
		{
			const Expected<void> initialized = InitializeModule(index, context, visitState);
			if (!initialized.has_value())
			{
				Shutdown();
				return std::unexpected(initialized.error());
			}
		}
		m_initialized = true;
		return {};
	}

	Expected<void> RenderingModuleRegistry::InitializeModule(const std::size_t index, const RenderingModuleInitContext& context, std::vector<std::uint8_t>& visitState)
	{
		if (visitState[index] == 2)
		{
			return {};
		}
		const RenderingModuleDescriptor descriptor = m_modules[index]->GetDescriptor();
		if (visitState[index] == 1)
		{
			AE_UNEXPECTED(RenderError(std::format("Rendering module dependency cycle includes '{}'.", descriptor.name)));
		}
		if (!SupportsRenderingBackend(descriptor.supportedBackends, context.backend))
		{
			AE_UNEXPECTED(RenderError(std::format("Rendering module '{}' does not support the active backend.", descriptor.name)));
		}

		visitState[index] = 1;
		for (const RenderingModuleId dependency: descriptor.dependencies)
		{
			std::size_t dependencyIndex = 0;
			while (dependencyIndex < m_modules.size() && m_modules[dependencyIndex]->GetDescriptor().id != dependency)
			{
				++dependencyIndex;
			}
			if (dependencyIndex == m_modules.size())
			{
				AE_UNEXPECTED(RenderError(std::format("Rendering module '{}' has an unavailable dependency.", descriptor.name)));
			}
			AE_TRY_VOID(InitializeModule(dependencyIndex, context, visitState));
		}

		const Expected<void> initialized = m_modules[index]->Initialize(context);
		if (!initialized.has_value())
		{
			return std::unexpected(initialized.error());
		}
		visitState[index] = 2;
		m_initializeOrder.push_back(index);
		return {};
	}

	void RenderingModuleRegistry::Shutdown()
	{
		for (auto it = m_initializeOrder.rbegin(); it != m_initializeOrder.rend(); ++it)
		{
			m_modules[*it]->Shutdown();
		}
		m_initializeOrder.clear();
		m_initialized = false;
	}

	void RenderingModuleRegistry::BeginFrame(const RenderFramePacket& packet, const std::uint32_t frameSlot)
	{
		for (const std::size_t index: m_initializeOrder)
		{
			m_modules[index]->BeginFrame(packet, frameSlot);
		}
	}

	void RenderingModuleRegistry::ExtractFrame(RenderFramePacket& packet, const std::uint32_t frameSlot)
	{
		for (const std::size_t index: m_initializeOrder)
		{
			m_modules[index]->ExtractFrame(packet, frameSlot);
		}
	}

	void RenderingModuleRegistry::RegisterPasses(const RenderingModulePassContext& context)
	{
		for (const std::size_t index: m_initializeOrder)
		{
			m_modules[index]->RegisterPasses(context);
		}
	}

	RenderingModule* RenderingModuleRegistry::Find(const RenderingModuleId id) noexcept
	{
		for (const std::unique_ptr<RenderingModule>& module: m_modules)
		{
			if (module->GetDescriptor().id == id)
			{
				return module.get();
			}
		}
		return nullptr;
	}

	const RenderingModule* RenderingModuleRegistry::Find(const RenderingModuleId id) const noexcept
	{
		for (const std::unique_ptr<RenderingModule>& module: m_modules)
		{
			if (module->GetDescriptor().id == id)
			{
				return module.get();
			}
		}
		return nullptr;
	}
} // namespace aether
