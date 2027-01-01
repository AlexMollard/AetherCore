#include "platform/Window.hpp"

#include <algorithm>

#define GLFW_INCLUDE_NONE
#include <GLFW/glfw3.h>

#ifdef _WIN32
#	ifndef NOMINMAX
#		define NOMINMAX
#	endif
#	ifndef WIN32_LEAN_AND_MEAN
#		define WIN32_LEAN_AND_MEAN
#	endif
#	include <Windows.h>
#	include <shobjidl.h>
#	include <wrl/client.h>
#	define GLFW_EXPOSE_NATIVE_WIN32
#	include <GLFW/glfw3native.h>
#endif

namespace aether
{
	void Window::SetTaskbarProgress(const float fraction)
	{
#ifdef _WIN32
		// GLFW has already started COM on this thread. Made anew each time: it is only asked for
		// when a job moves on, and a kept one would have to be let go before GLFW stops COM.
		Microsoft::WRL::ComPtr<ITaskbarList3> taskbar;
		if (m_window == nullptr || FAILED(CoCreateInstance(CLSID_TaskbarList, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&taskbar))) || FAILED(taskbar->HrInit()))
		{
			return;
		}
		HWND hwnd = glfwGetWin32Window(m_window);
		taskbar->SetProgressState(hwnd, fraction < 0.0f ? TBPF_NOPROGRESS : TBPF_NORMAL);
		if (fraction >= 0.0f)
		{
			constexpr ULONGLONG kWhole = 1000;
			taskbar->SetProgressValue(hwnd, static_cast<ULONGLONG>(std::min(fraction, 1.0f) * static_cast<float>(kWhole)), kWhole);
		}
#else
		static_cast<void>(fraction);
#endif
	}

	void Window::RequestAttention()
	{
		if (m_window != nullptr && !IsFocused())
		{
			glfwRequestWindowAttention(m_window);
		}
	}
} // namespace aether
