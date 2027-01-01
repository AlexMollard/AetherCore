#include "platform/Window.hpp"

#include <utility>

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
#	include <shellapi.h>
#	define GLFW_EXPOSE_NATIVE_WIN32
#	include <GLFW/glfw3native.h>
#endif

// An application-drawn title bar. The window keeps every style bit of an ordinary one, so the
// system still gives it a shadow, resize borders, snapping and its system menu. Only the strip
// Windows would draw the caption in is handed to the client area.
namespace aether
{
#ifdef _WIN32
	struct WindowTitleBarProc
	{
		static constexpr const wchar_t* kOwnerProperty = L"AetherCoreWindow";
		// GLFW registers one window class, so every window has the same procedure underneath.
		static inline WNDPROC previous = nullptr;

		[[nodiscard]] static int FrameThickness(HWND hwnd)
		{
			const UINT dpi = GetDpiForWindow(hwnd);
			return GetSystemMetricsForDpi(SM_CYSIZEFRAME, dpi) + GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi);
		}

		// A maximised window that covers an auto-hidden taskbar's edge stops it coming back.
		static void LeaveRoomForHiddenTaskbar(HWND hwnd, RECT& client)
		{
			APPBARDATA state{.cbSize = sizeof(APPBARDATA)};
			if ((SHAppBarMessage(ABM_GETSTATE, &state) & ABS_AUTOHIDE) == 0)
			{
				return;
			}
			MONITORINFO monitor{.cbSize = sizeof(MONITORINFO)};
			if (GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &monitor) == 0)
			{
				return;
			}
			const auto hiddenOn = [&](const UINT edge)
			{
				APPBARDATA bar{.cbSize = sizeof(APPBARDATA), .uEdge = edge, .rc = monitor.rcMonitor};
				return SHAppBarMessage(ABM_GETAUTOHIDEBAREX, &bar) != 0;
			};
			client.left += hiddenOn(ABE_LEFT) ? 2 : 0;
			client.top += hiddenOn(ABE_TOP) ? 2 : 0;
			client.right -= hiddenOn(ABE_RIGHT) ? 2 : 0;
			client.bottom -= hiddenOn(ABE_BOTTOM) ? 2 : 0;
		}

		[[nodiscard]] static TitleBarArea Hit(const Window& window, HWND hwnd, POINT screen)
		{
			ScreenToClient(hwnd, &screen);
			const float edge = IsZoomed(hwnd) != 0 ? 0.0f : static_cast<float>(FrameThickness(hwnd)) * 0.5f;
			return HitTitleBar(window.m_titleBar, static_cast<float>(screen.x), static_cast<float>(screen.y), edge);
		}

		[[nodiscard]] static TitleBarArea ButtonFromHit(const WPARAM hit)
		{
			switch (hit)
			{
				case HTMINBUTTON:
					return TitleBarArea::Minimize;
				case HTMAXBUTTON:
					return TitleBarArea::Maximize;
				case HTCLOSE:
					return TitleBarArea::Close;
				default:
					return TitleBarArea::None;
			}
		}

		static void Press(HWND hwnd, const TitleBarArea button)
		{
			switch (button)
			{
				case TitleBarArea::Minimize:
					ShowWindow(hwnd, SW_MINIMIZE);
					break;
				case TitleBarArea::Maximize:
					ShowWindow(hwnd, IsZoomed(hwnd) != 0 ? SW_RESTORE : SW_MAXIMIZE);
					break;
				case TitleBarArea::Close:
					// Posted, so it is seen where every other close request is: in the event pump.
					PostMessageW(hwnd, WM_CLOSE, 0, 0);
					break;
				default:
					break;
			}
		}

		static LRESULT CALLBACK Proc(HWND hwnd, const UINT message, const WPARAM wParam, const LPARAM lParam)
		{
			auto* window = static_cast<Window*>(GetPropW(hwnd, kOwnerProperty));
			if (window == nullptr || window->m_mode != Window::Mode::Windowed)
			{
				return CallWindowProcW(previous, hwnd, message, wParam, lParam);
			}

			switch (message)
			{
				case WM_NCCALCSIZE:
				{
					if (wParam == FALSE || IsIconic(hwnd) != 0)
					{
						break;
					}
					RECT& client = reinterpret_cast<NCCALCSIZE_PARAMS*>(lParam)->rgrc[0];
					const LONG top = client.top;
					const LRESULT result = CallWindowProcW(previous, hwnd, message, wParam, lParam);
					client.top = top;
					if (IsZoomed(hwnd) != 0)
					{
						// A maximised window hangs over the screen by its borders.
						client.top += FrameThickness(hwnd);
						LeaveRoomForHiddenTaskbar(hwnd, client);
					}
					return result;
				}
				case WM_NCHITTEST:
				{
					const LRESULT system = CallWindowProcW(previous, hwnd, message, wParam, lParam);
					if (system != HTCLIENT)
					{
						return system;
					}
					const POINT screen{static_cast<short>(LOWORD(lParam)), static_cast<short>(HIWORD(lParam))};
					switch (Hit(*window, hwnd, screen))
					{
						case TitleBarArea::Drag:
							return HTCAPTION;
						case TitleBarArea::ResizeTop:
							return HTTOP;
						case TitleBarArea::Minimize:
							return HTMINBUTTON;
						case TitleBarArea::Maximize:
							return HTMAXBUTTON; // also what opens the Windows 11 snap menu
						case TitleBarArea::Close:
							return HTCLOSE;
						case TitleBarArea::None:
							return HTCLIENT;
					}
					return HTCLIENT;
				}
				case WM_NCMOUSEMOVE:
				{
					window->m_titleBarHover = ButtonFromHit(wParam);
					TRACKMOUSEEVENT track{.cbSize = sizeof(TRACKMOUSEEVENT), .dwFlags = TME_LEAVE | TME_NONCLIENT, .hwndTrack = hwnd};
					TrackMouseEvent(&track);
					break;
				}
				case WM_MOUSEMOVE:
				case WM_NCMOUSELEAVE:
					window->m_titleBarHover = TitleBarArea::None;
					window->m_titleBarPressed = TitleBarArea::None;
					break;
				// Windows would draw its own buttons while these are held, so they stop here.
				case WM_NCLBUTTONDOWN:
				case WM_NCLBUTTONDBLCLK:
					window->m_titleBarPressed = ButtonFromHit(wParam);
					if (window->m_titleBarPressed != TitleBarArea::None)
					{
						return 0;
					}
					break;
				case WM_NCLBUTTONUP:
				{
					const TitleBarArea pressed = std::exchange(window->m_titleBarPressed, TitleBarArea::None);
					if (pressed != TitleBarArea::None)
					{
						if (pressed == ButtonFromHit(wParam))
						{
							window->m_titleBarHover = TitleBarArea::None;
							Press(hwnd, pressed);
						}
						return 0;
					}
					break;
				}
				default:
					break;
			}
			return CallWindowProcW(previous, hwnd, message, wParam, lParam);
		}
	};
#endif

	void Window::InstallTitleBar([[maybe_unused]] const int clientWidth, [[maybe_unused]] const int clientHeight)
	{
#ifdef _WIN32
		HWND hwnd = glfwGetWin32Window(m_window);
		if (SetPropW(hwnd, WindowTitleBarProc::kOwnerProperty, this) == 0)
		{
			return;
		}
		// Before anything else hooks the window, and left in place until it is destroyed.
		WindowTitleBarProc::previous = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&WindowTitleBarProc::Proc)));
		m_customTitleBar = true;
		SetClientSize(clientWidth, clientHeight);
#endif
	}

	void Window::RemoveTitleBar()
	{
#ifdef _WIN32
		if (m_customTitleBar)
		{
			RemovePropW(glfwGetWin32Window(m_window), WindowTitleBarProc::kOwnerProperty);
			m_customTitleBar = false;
		}
#endif
	}

	void Window::SetClientSize(const int width, const int height)
	{
#ifdef _WIN32
		if (m_customTitleBar && m_mode == Mode::Windowed)
		{
			// GLFW would add room for the caption this window does not have.
			HWND hwnd = glfwGetWin32Window(m_window);
			RECT frame{0, 0, width, height};
			AdjustWindowRectExForDpi(&frame, static_cast<DWORD>(GetWindowLongPtrW(hwnd, GWL_STYLE)), FALSE, static_cast<DWORD>(GetWindowLongPtrW(hwnd, GWL_EXSTYLE)), GetDpiForWindow(hwnd));
			SetWindowPos(hwnd, nullptr, 0, 0, frame.right - frame.left, frame.bottom, SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
			return;
		}
#endif
		glfwSetWindowSize(m_window, width, height);
	}

	bool Window::IsMaximized() const
	{
		return m_window != nullptr && glfwGetWindowAttrib(m_window, GLFW_MAXIMIZED) == GLFW_TRUE;
	}

	void Window::SetTitleBarLayout(TitleBarLayout layout)
	{
		m_titleBar = std::move(layout);
	}
} // namespace aether
