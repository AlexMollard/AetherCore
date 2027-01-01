#include "launcher/LauncherUpdater.hpp"

#ifdef AETHERCORE_UPDATE_URL
#	include <array>
#	include <cwchar>
#	include <exception>
#	include <filesystem>
#	include <mutex>
#	include <optional>
#	include <thread>
#	include <utility>

#	ifndef NOMINMAX
#		define NOMINMAX
#	endif
#	ifndef WIN32_LEAN_AND_MEAN
#		define WIN32_LEAN_AND_MEAN
#	endif
#	include <windows.h>

#	include <tlhelp32.h>

#	include <Velopack.hpp>

#	include "io/PlatformPaths.hpp"
#	include "utils/Logger.hpp"
#endif

namespace aether::app::launcher
{
#ifdef AETHERCORE_UPDATE_URL
	namespace
	{
		constexpr const char* kCloseOthers = "Close the Editor and any other AetherCore windows, then update again.";

		// The updater kills every process running from the install folder, unsaved work included.
		bool IsAnotherInstalledProcessRunning()
		{
			// The executables live in <install>/current; the updater's reach is all of <install>.
			const std::wstring root = (io::PlatformPaths::GetExecutableDir().parent_path() / "").make_preferred().wstring();
			const HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
			if (snapshot == INVALID_HANDLE_VALUE)
			{
				return true;
			}
			bool found = false;
			PROCESSENTRY32W entry{};
			entry.dwSize = sizeof(entry);
			for (BOOL more = Process32FirstW(snapshot, &entry); more && !found; more = Process32NextW(snapshot, &entry))
			{
				if (entry.th32ProcessID == GetCurrentProcessId())
				{
					continue;
				}
				const HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, entry.th32ProcessID);
				if (process == nullptr)
				{
					continue;
				}
				std::array<wchar_t, 32768> path{};
				DWORD length = static_cast<DWORD>(path.size());
				found = QueryFullProcessImageNameW(process, 0, path.data(), &length) && _wcsnicmp(path.data(), root.c_str(), root.size()) == 0;
				CloseHandle(process);
			}
			CloseHandle(snapshot);
			return found;
		}
	} // namespace

	struct LauncherUpdater::State
	{
		mutable std::mutex mutex;
		UpdateStatus status;
		bool downloaded = false;
		std::string warning; // logged from the main thread: the logger may be gone before a worker ends

		// Written by a worker before it publishes status.version or downloaded, read only after.
		std::optional<Velopack::UpdateManager> manager;
		std::optional<Velopack::UpdateInfo> info;
	};

	void RunInstallerHooks()
	{
		// An update is applied only when asked for, never because one was left downloaded.
		Velopack::VelopackApp::Build().SetAutoApplyOnStartup(false).Run();
	}

	// Workers are detached and share ownership of the state, so closing the Launcher never
	// waits for the network.
	LauncherUpdater::LauncherUpdater()
	      : m_state(std::make_shared<State>())
	{
		std::thread(
		        [state = m_state]()
		        {
			        try
			        {
				        state->manager.emplace(AETHERCORE_UPDATE_URL);
			        }
			        catch (const std::exception&)
			        {
				        return; // not an installed copy
			        }
			        try
			        {
				        state->info = state->manager->CheckForUpdates();
				        if (!state->info)
				        {
					        return;
				        }
				        const std::string& version = state->info->TargetFullRelease.Version;
				        const bool mayChangeProjects = UpdateMayChangeProjects(state->manager->GetCurrentVersion(), version);
				        const std::scoped_lock lock(state->mutex);
				        state->status.version = version;
				        state->status.mayChangeProjects = mayChangeProjects;
			        }
			        catch (const std::exception& exception)
			        {
				        const std::scoped_lock lock(state->mutex);
				        state->warning = exception.what();
			        }
		        })
		        .detach();
	}

	UpdateStatus LauncherUpdater::Status() const
	{
		const std::scoped_lock lock(m_state->mutex);
		return m_state->status;
	}

	void LauncherUpdater::Download()
	{
		const bool blocked = IsAnotherInstalledProcessRunning();
		{
			const std::scoped_lock lock(m_state->mutex);
			if (m_state->status.version.empty() || m_state->status.downloadPercent >= 0)
			{
				return;
			}
			m_state->status.error = blocked ? kCloseOthers : "";
			if (blocked)
			{
				return;
			}
			m_state->status.downloadPercent = 0;
		}
		std::thread(
		        [state = m_state]()
		        {
			        std::string error;
			        try
			        {
				        state->manager->DownloadUpdates(
				                *state->info,
				                [](void* user, std::size_t percent)
				                {
					                auto& target = *static_cast<State*>(user);
					                const std::scoped_lock lock(target.mutex);
					                target.status.downloadPercent = static_cast<int>(percent);
				                },
				                state.get());
			        }
			        catch (const std::exception& exception)
			        {
				        error = exception.what();
			        }
			        const std::scoped_lock lock(state->mutex);
			        state->status.downloadPercent = -1;
			        state->downloaded = error.empty();
			        if (!error.empty())
			        {
				        state->status.error = "The update could not be downloaded. Check your connection and try again.";
				        state->warning = std::move(error);
			        }
		        })
		        .detach();
	}

	bool LauncherUpdater::InstallWhenReady()
	{
		const std::scoped_lock lock(m_state->mutex);
		if (!m_state->warning.empty())
		{
			AE_WARN(LogCategory::App, "Launcher update: {}", m_state->warning);
			m_state->warning.clear();
		}
		if (!std::exchange(m_state->downloaded, false))
		{
			return false;
		}
		if (IsAnotherInstalledProcessRunning())
		{
			m_state->status.error = kCloseOthers;
			return false;
		}
		try
		{
			m_state->manager->WaitExitThenApplyUpdates(*m_state->info);
			return true;
		}
		catch (const std::exception& exception)
		{
			AE_WARN(LogCategory::App, "Launcher update could not start: {}", exception.what());
			m_state->status.error = "The update could not be installed. Check the log for details.";
			return false;
		}
	}
#else
	struct LauncherUpdater::State
	{
	};

	void RunInstallerHooks() {}

	LauncherUpdater::LauncherUpdater() = default;

	UpdateStatus LauncherUpdater::Status() const
	{
		return {};
	}

	void LauncherUpdater::Download() {}

	bool LauncherUpdater::InstallWhenReady()
	{
		return false;
	}
#endif
} // namespace aether::app::launcher
