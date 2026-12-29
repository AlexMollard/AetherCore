#pragma once

#include <functional>
#include <string>
#include <unordered_set>
#include <utility>

namespace aether::app::scene
{
	// the model has never been imported, that resolve fails and the entity loses
	struct ModelBakeHook
	{
		std::function<bool(const std::string& vfsModelPath, std::string& error)> ensureBaked;

		// For one scene load. The check hashes the whole source file, and a scene asks once per
		// primitive entity: 225 reads of a 70 MB city took half a minute.
		[[nodiscard]] std::function<bool(const std::string&, std::string&)> OncePerModel() const
		{
			return [ensure = ensureBaked, ready = std::unordered_set<std::string>{}](const std::string& path, std::string& error) mutable
			{
				if (ready.contains(path))
				{
					return true;
				}
				if (!ensure(path, error))
				{
					return false;
				}
				ready.insert(path);
				return true;
			};
		}
	};
} // namespace aether::app::scene
