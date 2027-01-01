#pragma once

#include <memory>
#include <string>
#include <string_view>

namespace aether::app::launcher
{
	struct UpdateStatus
	{
		std::string version; // empty while no update is known
		bool mayChangeProjects = false;
		int downloadPercent = -1; // negative when not downloading
		std::string error;
	};

	// 0.x minor releases may change project formats (docs/support-policy.md); patches do not.
	[[nodiscard]] inline bool UpdateMayChangeProjects(std::string_view current, std::string_view next)
	{
		const auto majorMinor = [](std::string_view version) { return version.substr(0, version.find('.', version.find('.') + 1)); };
		return majorMinor(current) != majorMinor(next);
	}

	// Answers the installer's own launches (install, update, uninstall), which never return.
	// Call before anything else in main.
	void RunInstallerHooks();

	// Looks for a newer release in the background. Does nothing in a build that was not installed.
	class LauncherUpdater final
	{
	public:
		LauncherUpdater();

		[[nodiscard]] UpdateStatus Status() const;
		void Download();
		// Call every frame. True once the downloaded update is waiting for this process to exit.
		[[nodiscard]] bool InstallWhenReady();

	private:
		struct State;
		std::shared_ptr<State> m_state;
	};
} // namespace aether::app::launcher
