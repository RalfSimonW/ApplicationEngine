#include "Window.h"
#include "WindowsMessageMap.h"
#include "spdlog.h"
#include "ResizeDiag.h"
#include "WindowsThrowMacros.h"
#include "imgui_impl_win32.h"

#include <iostream>
#include <vector>

#include <sstream>
#include <string>
#include <windowsx.h> // GET_X_LPARAM / GET_Y_LPARAM

namespace
{
#if RESIZE_DIAG_ENABLED
	constexpr UINT_PTR kResizeDiagEndTimerId = 2;
	constexpr UINT kResizeDiagSettleDelayMs = 250;
#endif

#if RESIZE_DIAG_ENABLED
	void LogCaptureState(
		const char* reason,
		HWND hwnd,
		HWND previousCapture)
	{
		ResizeDiag::Log(
			"Capture %s hwnd=%p tid=%lu previous=%p current=%p",
			reason,
			hwnd,
			GetCurrentThreadId(),
			previousCapture,
			GetCapture());
	}
#endif

	HWND TraceSetCapture(HWND hwnd, const char* site)
	{
		const HWND before = GetCapture();
		const HWND previous = ::SetCapture(hwnd);

#if RESIZE_DIAG_ENABLED
		ResizeDiag::Log(
			"CaptureCall op=SetCapture site=%s hwnd=%p "
			"tid=%lu before=%p previous=%p after=%p",
			site,
			hwnd,
			static_cast<unsigned long>(GetCurrentThreadId()),
			before,
			previous,
			GetCapture());

		ResizeDiag::LogCaptureMessage(
			"SetCapture-post",
			hwnd,
			0,
			0,
			0);
#endif

		return previous;
	}

	BOOL TraceReleaseCapture(const char* site)
	{
		const HWND before = GetCapture();
		const BOOL released = ::ReleaseCapture();

#if RESIZE_DIAG_ENABLED
		ResizeDiag::Log(
			"CaptureCall op=ReleaseCapture site=%s "
			"tid=%lu before=%p result=%d after=%p",
			site,
			static_cast<unsigned long>(GetCurrentThreadId()),
			before,
			released ? 1 : 0,
			GetCapture());

		ResizeDiag::LogCaptureMessage(
			"ReleaseCapture-post",
			before,
			0,
			0,
			0);
#endif

		return released;
	}

#if RESIZE_DIAG_ENABLED
	static const char* InputMessageName(UINT msg)
	{
		switch (msg)
		{
		case WM_NCHITTEST:       return "WM_NCHITTEST";
		case WM_SIZING:          return "WM_SIZING";
		case WM_MOUSEMOVE:       return "WM_MOUSEMOVE";
		case WM_MOUSELEAVE:      return "WM_MOUSELEAVE";
		case WM_CAPTURECHANGED:  return "WM_CAPTURECHANGED";
		default:                 return nullptr;
		}
	}
#endif

#if RESIZE_DIAG_ENABLED
	static void TraceWindowInput(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
	{
		const char* name = InputMessageName(msg);
		if (!name)
			return;

		// WM_MOUSEMOVE can arrive very frequently. Keep enough samples to see
		// whether input is reaching the main or floating HWND.
		if (msg == WM_MOUSEMOVE)
		{
			static thread_local ULONGLONG lastMouseMoveLog = 0;
			const ULONGLONG now = GetTickCount64();

			if (now - lastMouseMoveLog < 100)
				return;

			lastMouseMoveLog = now;
		}

		std::ostringstream line;
		line << "INPUT"
			<< " msg=" << name
			<< " hwnd=0x" << std::hex
			<< reinterpret_cast<uintptr_t>(hwnd)
			<< " capture=0x"
			<< reinterpret_cast<uintptr_t>(GetCapture());

		if (msg == WM_NCHITTEST)
		{
			// WM_NCHITTEST coordinates are in screen coordinates.
			line << " screen=("
				<< std::dec << GET_X_LPARAM(lParam) << ","
				<< GET_Y_LPARAM(lParam) << ")";
		}
		else if (msg == WM_MOUSEMOVE)
		{
			// WM_MOUSEMOVE coordinates are client-relative.
			line << " client=("
				<< std::dec << GET_X_LPARAM(lParam) << ","
				<< GET_Y_LPARAM(lParam) << ")"
				<< " buttons=0x" << std::hex << wParam;
		}
		else if (msg == WM_SIZING && lParam != 0)
		{
			const RECT* rect = reinterpret_cast<const RECT*>(lParam);
			line << " edge=" << std::dec << wParam
				<< " rect=(" << rect->left << "," << rect->top
				<< ")-(" << rect->right << "," << rect->bottom << ")";
		}
		else if (msg == WM_CAPTURECHANGED)
		{
			line << " newCapture=0x"
				<< reinterpret_cast<uintptr_t>(reinterpret_cast<HWND>(lParam));
		}

		// Use the string-taking form of the ResizeDiag::Log you added in Step 1.
		const std::string message = line.str();
		ResizeDiag::Log("%s", message.c_str());
	}
#endif
}

// Window class stuff
Window::WindowClass Window::WindowClass::wndClass;

// Message display stuff
static WindowsMessageMap winMessageMap;

// Forward declare Win32 message handler located in imgui_impl_win32.cpp
extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);
extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandlerEx(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam, ImGuiIO& io);

Window::WindowClass::WindowClass() noexcept
	:
	hInst(GetModuleHandle(nullptr))
{
	ImGui_ImplWin32_EnableDpiAwareness();

	WNDCLASSEX wc = { 0 };
	wc.cbSize = sizeof(wc);
	wc.style = CS_OWNDC;
	wc.lpfnWndProc = HandleMsgSetup;
	wc.cbClsExtra = 0;
	wc.cbWndExtra = 0;
	wc.hInstance = GetInstance();
	wc.hIcon = static_cast<HICON>(LoadImage(GetInstance(), 0, IMAGE_ICON, 32, 32, 0));
	wc.hCursor = nullptr;
	wc.hbrBackground = nullptr;
	wc.lpszMenuName = nullptr;
	wc.lpszClassName = GetName();
	wc.hIconSm = static_cast<HICON>(LoadImage(GetInstance(), 0,	IMAGE_ICON, 16, 16, 0));
	RegisterClassEx(&wc);
}

Window::WindowClass::~WindowClass()
{
	UnregisterClass(wndClassName, GetInstance());
}

const char* Window::WindowClass::GetName() noexcept
{
	return wndClassName;
}

HINSTANCE Window::WindowClass::GetInstance() noexcept
{
	return wndClass.hInst;
}


void Window::QueueInputEvent(const InputEvent& event)
{
	std::lock_guard<std::mutex> lock(inputMutex);
	pendingInput.push_back(event);
}

std::vector<Window::InputEvent> Window::DrainInputEvents()
{
	std::vector<InputEvent> events;

	{
		std::lock_guard<std::mutex> lock(inputMutex);
		events.reserve(pendingInput.size());

		while (!pendingInput.empty())
		{
			events.push_back(pendingInput.front());
			pendingInput.pop_front();
		}
	}

	return events;
}

// Window Stuff
Window::Window(int width, int height, const char* name)
	:
	width(width),
	height(height)
{
	// Calculate window size based on desired client region size
	RECT wr;
	wr.left = 0;
	wr.right = width + wr.left;
	wr.top = 0;
	wr.bottom = height + wr.top;
	if (AdjustWindowRect(&wr, WS_POPUP | WS_THICKFRAME | WS_MINIMIZEBOX | WS_MAXIMIZEBOX | WS_SYSMENU | WS_VISIBLE, FALSE) == 0)
	{
		throw WND_LAST_EXCEPT();
	}
	// Create window and get window handle
	hWnd = CreateWindow(
		WindowClass::GetName(), name,
		WS_POPUP | WS_THICKFRAME | WS_MINIMIZEBOX |	WS_MAXIMIZEBOX | WS_SYSMENU | WS_VISIBLE, CW_USEDEFAULT, CW_USEDEFAULT,
		wr.right - wr.left, wr.bottom - wr.top,	nullptr, nullptr, WindowClass::GetInstance(), this);
	// Check for error
	if (hWnd == nullptr)
	{
		throw WND_LAST_EXCEPT();
	}
	// Newly created windows start off as hidden
	ShowWindow(hWnd, SW_SHOWDEFAULT);

	// Register mouse raw input device
	RAWINPUTDEVICE rid;
	rid.usUsagePage = 0x01; // Mouse page
	rid.usUsage = 0x02; // Mouse usage
	rid.dwFlags = 0;
	rid.hwndTarget = nullptr;
	if (RegisterRawInputDevices(&rid, 1, sizeof(rid)) == FALSE)
	{
		throw WND_LAST_EXCEPT();
	}
}

Window::~Window()
{
	DestroyWindow(hWnd);

	ShutdownGraphics();
}

void Window::InitializeGraphics()
{
	if (!pGfx)
	{
		pGfx = std::make_unique<Graphics>(hWnd, width, height);
	}
}

void Window::RequestResize(UINT width, UINT height, bool resizeScene) noexcept
{
	if (width == 0 || height == 0)
		return;

	std::lock_guard<std::mutex> lock(resizeMutex);
	pendingResize = { width, height, resizeScene };
}

void Window::ApplyPendingResize()
{
	PendingResizeRequest request;
	{
		std::lock_guard<std::mutex> lock(resizeMutex);
		request = pendingResize;
		pendingResize = {};
	}

	if (request.width == 0 || request.height == 0 || !pGfx)
		return;

#if RESIZE_DIAG_ENABLED
	ResizeDiag::Log(
		"ApplyPendingResize consumed hwnd=%p size=%ux%u resizeScene=%d",
		hWnd,
		request.width,
		request.height,
		request.resizeScene ? 1 : 0);
#endif

	pGfx->OnWindowSizeChanged(
		static_cast<int>(request.width),
		static_cast<int>(request.height),
		request.resizeScene
	);
}

void Window::PublishImGuiCaptureState()
{
	const ImGuiIO& io = ImGui::GetIO();

	static bool lastWantCaptureKeyboard = false;

	if (io.WantCaptureKeyboard != lastWantCaptureKeyboard)
	{

#if RESIZE_DIAG_ENABLED
		ResizeDiag::Log(
			"ImGui keyboard capture changed: want=%d text=%d activeItem=%d",
			io.WantCaptureKeyboard ? 1 : 0,
			io.WantTextInput ? 1 : 0,
			ImGui::IsAnyItemActive() ? 1 : 0);
#endif

		lastWantCaptureKeyboard = io.WantCaptureKeyboard;
	}

	imguiWantsMouse.store(io.WantCaptureMouse, std::memory_order_relaxed);
	imguiWantsKeyboard.store(io.WantCaptureKeyboard, std::memory_order_relaxed);
	imguiItemHovered.store(ImGui::IsAnyItemHovered(), std::memory_order_relaxed);

	const int requestedCursor =
		static_cast<int>(ImGui::GetMouseCursor());

	imguiMouseCursor.store(
		requestedCursor,
		std::memory_order_relaxed);

#if RESIZE_DIAG_ENABLED
	static int lastLoggedCursor = -1;
	if (requestedCursor != lastLoggedCursor)
	{
		ResizeDiag::Log(
			"Cursor publish requested=%d",
			requestedCursor);
		lastLoggedCursor = requestedCursor;
	}
#endif

	imguiWantsTextInput.store(io.WantTextInput, std::memory_order_relaxed);
	imguiHasActiveItem.store(ImGui::IsAnyItemActive(), std::memory_order_relaxed);

}

void Window::ApplyQueuedInputToImGui()
{
	ImGuiIO& io = ImGui::GetIO();

	const int noMouse =
		pendingImGuiNoMouse.exchange(-1, std::memory_order_acq_rel);

	if (noMouse == 0)
		io.ConfigFlags &= ~ImGuiConfigFlags_NoMouse;
	else if (noMouse == 1)
		io.ConfigFlags |= ImGuiConfigFlags_NoMouse;

	const auto events = DrainInputEvents();
	for (const auto& event : events)
	{
		switch (event.type)
		{
		case InputEvent::Type::MousePosition:
			io.AddMousePosEvent(event.x, event.y);
			break;

		case InputEvent::Type::MouseButton:
			io.AddMouseButtonEvent(
				static_cast<int>(event.code),
				event.down
			);
			break;

		case InputEvent::Type::MouseWheel:
			io.AddMouseWheelEvent(event.x, event.y);
			break;

		case InputEvent::Type::Win32KeyboardMessage:
			ImGui_ImplWin32_WndProcHandlerEx(
				hWnd, event.message, event.wParam, event.lParam, io);

			switch (event.message)
			{
			case WM_KEYDOWN:
			case WM_SYSKEYDOWN:
			{
				const bool isSpace = event.wParam == VK_SPACE;
				const bool wantsKeyboard =
					imguiWantsKeyboard.load(std::memory_order_relaxed);
				const bool textInputActive =
					imguiWantsTextInput.load(std::memory_order_relaxed);
				const bool itemActive =
					imguiHasActiveItem.load(std::memory_order_relaxed);

				const bool allowAppKey = !wantsKeyboard ||
					(isSpace && !textInputActive && !itemActive);

				const bool isRepeat = (event.lParam & 0x40000000) != 0;
				if (allowAppKey &&
					(!isRepeat || kbd.AutorepeatIsEnabled()))
				{
					kbd.OnKeyPressed(
						static_cast<unsigned char>(event.wParam));

					if (isSpace)
						spaceForwardedToApp = true;
				}
				break;
			}

			case WM_KEYUP:
			case WM_SYSKEYUP:
			{
				const bool isSpace = event.wParam == VK_SPACE;
				const bool wantsKeyboard =
					imguiWantsKeyboard.load(std::memory_order_relaxed);
				const bool textInputActive =
					imguiWantsTextInput.load(std::memory_order_relaxed);
				const bool itemActive =
					imguiHasActiveItem.load(std::memory_order_relaxed);

				const bool allowAppKey = !wantsKeyboard ||
					(isSpace && !textInputActive && !itemActive);

				const bool allowSpaceRelease =
					isSpace && spaceForwardedToApp;

				if (allowAppKey || allowSpaceRelease)
				{
					kbd.OnKeyReleased(
						static_cast<unsigned char>(event.wParam));

					if (isSpace)
						spaceForwardedToApp = false;
				}
				break;
			}

			case WM_CHAR:
				if (!imguiWantsKeyboard.load(std::memory_order_relaxed))
				{
					kbd.OnChar(static_cast<unsigned char>(event.wParam));
				}
				break;

			case WM_KILLFOCUS:
				kbd.ClearState();
				spaceForwardedToApp = false;
				break;
			}

			if (event.wParam == VK_SPACE &&
				(event.message == WM_KEYDOWN || event.message == WM_SYSKEYDOWN ||
					event.message == WM_KEYUP || event.message == WM_SYSKEYUP))
			{
#if RESIZE_DIAG_ENABLED
				ResizeDiag::Log(
					"ApplyQueuedInputToImGui Space message=%u capture=%d pressed=%d",
					static_cast<unsigned int>(event.message),
					imguiWantsKeyboard.load(std::memory_order_relaxed) ? 1 : 0,
					kbd.KeyIsPressed(VK_SPACE) ? 1 : 0);
#endif
			}

			break;

		default:
			break; // We'll add keyboard, text, and focus next.
		}
	}
}

void Window::ShutdownGraphics()
{
	if (!pGfx)
		return;

	ImGui_ImplWin32_Shutdown();
	pGfx.reset();
}

void Window::SetTitle(const std::string& title)
{
	if (SetWindowText(hWnd, title.c_str()) == 0)
	{
		throw WND_LAST_EXCEPT();
	}
}

void Window::EnableCursor() noexcept
{
	cursorEnabled = true;
	ShowCursor();
	EnableImGuiMouse();
	FreeCursor();
}

void Window::DisableCursor() noexcept
{
	cursorEnabled = false;
	HideCursor();
	DisableImGuiMouse();
	ConfineCursor();
}

bool Window::CursorEnabled() const noexcept
{
	return cursorEnabled;
}

void Window::SetDoFrameCallback(const DoFrameCallbackFn& doFrameCallback)
{
	DoFrameCallback = doFrameCallback;
}

std::optional<int> Window::ProcessMessages() noexcept
{
	// Non-blocking message pump - While queue has messages, remove and dispatch them but do not block on empty queue
	MSG msg;
	while (PeekMessage(&msg, nullptr, 0, 0, PM_REMOVE)) 
	{
		//[DEBUG]
		//OutputDebugString(winMessageMap(msg.message, 0, 0).c_str());
		//spdlog::info(winMessageMap(msg.message, 0, 0).c_str());

		// Check for quit because peekmessage does not signal this via return val
		if (msg.message == WM_QUIT)
		{
			// Return optional wrapping int (arg to PostQuitMessage is in wparam) signals quit
			return (int)msg.wParam;
		}

		// TranslateMessage will post auxilliary WM_CHAR messages from key msgs
		TranslateMessage(&msg);
		DispatchMessage(&msg);
	}

	// Return empty optional when not quitting app
	return {};
}

Graphics& Window::Gfx()
{
	if (!pGfx)
	{
		throw WND_NOGFX_EXCEPT();
	}
	return *pGfx;
}

void Window::ConfineCursor() noexcept
{
	RECT rect;
	GetClientRect(hWnd, &rect);
	MapWindowPoints(hWnd, nullptr, reinterpret_cast<POINT*>(&rect), 2); // Map 2 points in the current window into screen space
	ClipCursor(&rect); // WinAPI
}

void Window::FreeCursor() noexcept
{
	ClipCursor(nullptr); // WinAPI
}

void Window::HideCursor() noexcept
{
	while (::ShowCursor(FALSE) >= 0); // WinAPI
}

void Window::ShowCursor() noexcept
{
	while (::ShowCursor(TRUE) < 0); // WinAPI
}

void Window::EnableImGuiMouse() noexcept
{
	pendingImGuiNoMouse.store(0, std::memory_order_release);
}

void Window::DisableImGuiMouse() noexcept
{
	pendingImGuiNoMouse.store(1, std::memory_order_release);
}

void Window::BeginWindowDrag()
{
	gDragging = true;

	GetCursorPos(&gDragStartCursor);
	GetWindowRect(hWnd, &gDragStartWindow);

	const HWND previousCapture = TraceSetCapture(hWnd, "BeginWindowDrag");
#if RESIZE_DIAG_ENABLED
	LogCaptureState("BeginWindowDrag", hWnd, previousCapture);
#endif

}

void Window::UpdateWindowDrag()
{
	if (!gDragging)
		return;

	POINT cursor{};
	GetCursorPos(&cursor);

	const int dx = cursor.x - gDragStartCursor.x;
	const int dy = cursor.y - gDragStartCursor.y;

	const int newX = gDragStartWindow.left + dx;
	const int newY = gDragStartWindow.top + dy;

	SetWindowPos(
		hWnd,
		nullptr,
		newX,
		newY,
		0,
		0,
		SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
}

void Window::EndWindowDrag()
{
	if (!gDragging)
		return;

	const HWND captureBefore = GetCapture();
	gDragging = false;

	if (captureBefore == hWnd)
		TraceReleaseCapture("EndWindowDrag");

#if RESIZE_DIAG_ENABLED
	LogCaptureState("EndWindowDrag", hWnd, captureBefore);
#endif
}

LRESULT CALLBACK Window::HandleMsgSetup(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) noexcept
{
	// Use create parameter passed in from CreateWindow() to store window class pointer at WinAPI side
	if (msg == WM_NCCREATE)
	{
		// Extract ptr to window class from creation data
		const CREATESTRUCTW* const pCreate = reinterpret_cast<CREATESTRUCTW*>(lParam);
		Window* const pWnd = static_cast<Window*>(pCreate->lpCreateParams);
		// Set WinAPI-managed user data to store ptr to window instance
		SetWindowLongPtr(hWnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(pWnd));
		// Set message proc to normal (non-setup) handler now that setup is finished
		SetWindowLongPtr(hWnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&Window::HandleMsgThunk));
		// forward message to window instance handler
		return pWnd->HandleMsg(hWnd, msg, wParam, lParam);
	}
	// If we get a message before the WM_NCCREATE message, handle with default handler
	return DefWindowProc(hWnd, msg, wParam, lParam);
}

LRESULT CALLBACK Window::HandleMsgThunk(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) noexcept
{
	// Retrieve ptr to window instance
	Window* const pWnd = reinterpret_cast<Window*>(GetWindowLongPtr(hWnd, GWLP_USERDATA));
	// Forward message to window instance handler
	return pWnd->HandleMsg(hWnd, msg, wParam, lParam);
}

LRESULT Window::HandleMsg(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) noexcept
{
	static std::string text;
	UINT_PTR uResult; // Set Timers return value
	static UINT sWidth = 0, sHeight = 0;
	
	static bool s_in_suspend = false;
	static bool s_minimized = false;
	static int mouseY = 0;

#if RESIZE_DIAG_ENABLED
	const auto sizeEvent = ++ResizeDiag::wmSizeCount;
#endif

#if RESIZE_DIAG_ENABLED
	switch (msg)
	{
	case WM_CAPTURECHANGED:
	case WM_LBUTTONDOWN:
	case WM_LBUTTONUP:
	case WM_RBUTTONDOWN:
	case WM_RBUTTONUP:
	case WM_NCLBUTTONDOWN:
	case WM_NCLBUTTONUP:
	case WM_ENTERSIZEMOVE:
	case WM_EXITSIZEMOVE:
		ResizeDiag::LogCaptureMessage(
			"main-pre",
			hWnd,
			msg,
			wParam,
			lParam);
		break;
	}

	TraceWindowInput(hWnd, msg, wParam, lParam);
#endif

	switch (msg)
	{
	case WM_NCCALCSIZE:

		break;

	case WM_NCHITTEST:
	{
#if RESIZE_DIAG_ENABLED
		const LRESULT defaultResult =
			DefWindowProc(hWnd, msg, wParam, lParam);

		RECT rect{};
		GetWindowRect(hWnd, &rect);

		ResizeDiag::Log(
			"Main WM_NCHITTEST hwnd=%p tid=%lu "
			"screen=(%d,%d) rect=(%ld,%ld)-(%ld,%ld) "
			"defaultResult=%lld",
			hWnd,
			static_cast<unsigned long>(GetCurrentThreadId()),
			GET_X_LPARAM(lParam),
			GET_Y_LPARAM(lParam),
			static_cast<long>(rect.left),
			static_cast<long>(rect.top),
			static_cast<long>(rect.right),
			static_cast<long>(rect.bottom),
			static_cast<long long>(defaultResult));
#endif
		break;
	}
	case WM_SIZE:
		sWidth = static_cast<UINT>(LOWORD(lParam));
		sHeight = static_cast<UINT>(HIWORD(lParam));
#if RESIZE_DIAG_ENABLED		
		ResizeDiag::Log(
			"WM_SIZE #%llu hwnd=%p size=%ux%u wParam=%llu",
			sizeEvent,
			hWnd,
			static_cast<unsigned>(sWidth),
			static_cast<unsigned>(sHeight),
			static_cast<unsigned long long>(wParam));
#endif
		RequestResize(sWidth, sHeight, !inSizemove);

		break;

	case WM_ENTERSIZEMOVE:

#if RESIZE_DIAG_ENABLED
		KillTimer(hWnd, kResizeDiagEndTimerId);
#endif

#if RESIZE_DIAG_ENABLED
		ResizeDiag::ResetResizeMeasurements();
#endif

		uResult = SetTimer(hWnd, 1, USER_TIMER_MINIMUM, NULL);
		if (uResult == 0)
		{
			// throw std::exception("No timer is available.");
			PostQuitMessage(0);
			return 0;
		}
		inSizemove = true;

		break;

	case WM_EXITSIZEMOVE:
		KillTimer(hWnd, 1);

		inSizemove = false;

		RECT rc;
		GetClientRect(hWnd, &rc);

		RequestResize(
			static_cast<UINT>(rc.right - rc.left),
			static_cast<UINT>(rc.bottom - rc.top),
			true
		);
		
#if RESIZE_DIAG_ENABLED
		SetTimer(
			hWnd,
			kResizeDiagEndTimerId,
			kResizeDiagSettleDelayMs,
			nullptr
		);
#endif

		break;

	case WM_TIMER:

#if RESIZE_DIAG_ENABLED
		if (wParam == kResizeDiagEndTimerId)
		{
			KillTimer(hWnd, kResizeDiagEndTimerId);

#if RESIZE_DIAG_ENABLED
			ResizeDiag::EndResizeMeasurements("resize settled");
#endif

			return 0;
		}
#endif

		if (inSizemove && wParam == 1)
			RedrawWindow(hWnd, nullptr, nullptr, RDW_INTERNALPAINT);
		
		return 0;

	case WM_PAINT: {
		if (inSizemove && pGfx && DoFrameCallback) {
			DoFrameCallback();
		}
		else
		{
			PAINTSTRUCT ps;
			std::ignore = BeginPaint(hWnd, &ps);
			EndPaint(hWnd, &ps);
		}

		break;
	}

	case WM_CLOSE:
		PostQuitMessage(0);

		return 0;

	case WM_ACTIVATE:
		OutputDebugString("activate\n");
		// Confine/free cursor on window to foreground/background if cursor disabled
		if (!cursorEnabled)
		{
			if (wParam & WA_ACTIVE)
			{
				OutputDebugString("activate => confine\n");
				ConfineCursor();
				HideCursor();
			}
			else
			{
				OutputDebugString("activate => free\n");
				FreeCursor();
				ShowCursor();
			}
		}

		break;

// ---- ---- ---- ---- ---- ---- ---- ---- ---- KEYBOARD MESSAGES ---- ---- ---- ---- ---- ---- ---- ---- ----
	case WM_KEYDOWN:
	case WM_SYSKEYDOWN:
	case WM_KEYUP:
	case WM_SYSKEYUP:
	case WM_CHAR:
	case WM_SETFOCUS:
	case WM_KILLFOCUS:
	{
		if (wParam == VK_SPACE &&
			(msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN ||
				msg == WM_KEYUP || msg == WM_SYSKEYUP))
		{
#if RESIZE_DIAG_ENABLED
			ResizeDiag::Log(
				"Window::HandleMsg Space message=%u",
				static_cast<unsigned int>(msg));
#endif
		}

		InputEvent event{};
		event.type = InputEvent::Type::Win32KeyboardMessage;
		event.message = msg;
		event.wParam = wParam;
		event.lParam = lParam;
		QueueInputEvent(event);
		break;
	}

// ---- ---- ---- ---- ---- ---- ---- ---- ---- MOUSE MESSAGES ---- ---- ---- ---- ---- ---- ---- ---- ----

	case WM_CAPTURECHANGED:

		break;

	case WM_MOUSELEAVE:
	{
		mouseLeaveTracking = false;

		if (mouse.IsInWindow())
		{
			mouse.OnMouseLeave();
		}
		break;
	}

	case WM_MOUSEMOVE:
	{
		const POINTS pt = MAKEPOINTS(lParam);

		// Convert using the window position that was in effect when this
		// WM_MOUSEMOVE was received. UpdateWindowDrag() calls SetWindowPos.
		POINT screenPt{
			static_cast<LONG>(pt.x),
			static_cast<LONG>(pt.y)
		};
		const BOOL screenPosValid = ClientToScreen(hWnd, &screenPt);

#if RESIZE_DIAG_ENABLED
		static bool boundaryStateKnown = false;
		static bool wasInsideClient = false;
		RECT clientRect{};

		if (GetClientRect(hWnd, &clientRect))
		{
			const POINT clientPt{
				static_cast<LONG>(pt.x),
				static_cast<LONG>(pt.y)
			};

			const bool insideClient =
				PtInRect(&clientRect, clientPt) != FALSE;

			if (!boundaryStateKnown || insideClient != wasInsideClient)
			{
				const HWND captureHwnd = GetCapture();

				ResizeDiag::Log(
					"Mouse boundary hwnd=%p tid=%lu inside=%d client=%ld,%ld "
					"screen=%ld,%ld screenValid=%d capture=%p capturedByThis=%d "
					"buttons=0x%llX dragging=%d titleDrag=%d wantsMouse=%d",
					hWnd,
					GetCurrentThreadId(),
					insideClient ? 1 : 0,
					clientPt.x,
					clientPt.y,
					screenPt.x,
					screenPt.y,
					screenPosValid ? 1 : 0,
					captureHwnd,
					captureHwnd == hWnd ? 1 : 0,
					static_cast<unsigned long long>(wParam),
					gDragging ? 1 : 0,
					titleBarDragActive ? 1 : 0,
					imguiWantsMouse.load(std::memory_order_relaxed) ? 1 : 0);

				boundaryStateKnown = true;
				wasInsideClient = insideClient;
			}
		}
#endif

		// Cursorless exclusive gets first dibs.
		if (!cursorEnabled)
		{
			UpdateWindowDrag();

			if (!mouse.IsInWindow())
			{
				TraceSetCapture(hWnd, "CursorlessMouseEnter");
				mouse.OnMouseEnter();
				HideCursor();
			}
			break;
		}

		// ImGui multi-viewport mouse positions are screen coordinates.
		// Queue before UpdateWindowDrag(), which changes the window position.
		if (screenPosValid)
		{
			InputEvent event{};
			event.type = InputEvent::Type::MousePosition;
			event.x = static_cast<float>(screenPt.x);
			event.y = static_cast<float>(screenPt.y);
			QueueInputEvent(event);
		}

		UpdateWindowDrag();

		if (!imguiWantsMouse.load(std::memory_order_relaxed))
		{
			break;
		}

		// Keep the app's mouse handling in client coordinates.
		if (pt.x >= 0 && pt.x < width && pt.y >= 0 && pt.y < height)
		{
			if (!mouseLeaveTracking)
			{
				TRACKMOUSEEVENT tme{};
				tme.cbSize = static_cast<DWORD>(sizeof(tme));
				tme.dwFlags = TME_LEAVE;
				tme.hwndTrack = hWnd;

				if (TrackMouseEvent(&tme))
				{
					mouseLeaveTracking = true;
				}
			}

			mouse.OnMouseMove(pt.x, pt.y);

			if (!mouse.IsInWindow())
			{
				mouse.OnMouseEnter();
			}
		}
		// Not in client -> maintain capture if a button is down.
		else
		{
			if (wParam & (MK_LBUTTON | MK_RBUTTON))
			{
				mouse.OnMouseMove(pt.x, pt.y);
			}
			// Button up -> release capture / log event for leaving.
			else
			{
				if (GetCapture() == hWnd)
					TraceReleaseCapture("WM_MOUSEMOVE-outside-no-buttons");
				if (mouse.IsInWindow())
				{
					mouse.OnMouseLeave();
				}
			}
		}
		break;
	}

	case WM_LBUTTONDOWN:
	{
		mouseY = static_cast<int>(HIWORD(lParam));

		const bool inCustomTitleBar =
			mouseY >= 0 && mouseY < TITLE_BAR_HEIGHT;

		const bool overImGuiItem =
			imguiItemHovered.load(std::memory_order_relaxed);

		if (inCustomTitleBar && !overImGuiItem)
		{
			titleBarDragActive = true;
			BeginWindowDrag();
			return 0;
		}

		titleBarDragActive = false;

		InputEvent event{};
		event.type = InputEvent::Type::MouseButton;
		event.code = 0; // ImGui left button
		event.down = true;
		QueueInputEvent(event);

		break;

	}
	case WM_RBUTTONDOWN:
	{
		InputEvent event{};
		event.type = InputEvent::Type::MouseButton;
		event.code = 1; // ImGui right button
		event.down = true;
		QueueInputEvent(event);

		if (imguiWantsMouse.load(std::memory_order_relaxed))
		{
			break;
		}
		const POINTS pt = MAKEPOINTS(lParam);
		mouse.OnRightPressed(pt.x, pt.y);
		break;
	}
	case WM_LBUTTONUP:
	{
		SetForegroundWindow(hWnd);

		if (!cursorEnabled)
		{
			OutputDebugString("lclick => recapture\n");
			ConfineCursor();
			HideCursor();
		}

		const bool wasTitleBarDrag = titleBarDragActive;
		titleBarDragActive = false;

		if (wasTitleBarDrag)
		{
			EndWindowDrag();
		}

		if (!wasTitleBarDrag)
		{
			InputEvent event{};
			event.type = InputEvent::Type::MouseButton;
			event.code = 0;
			event.down = false;
			QueueInputEvent(event);
		}

		if (imguiWantsMouse.load(std::memory_order_relaxed))
		{
			break;
		}
		const POINTS pt = MAKEPOINTS(lParam);
		mouse.OnLeftReleased(pt.x, pt.y);
		// Release mouse if outside of window
		if (pt.x < 0 || pt.x >= width || pt.y < 0 || pt.y >= height)
		{
			TraceReleaseCapture("WM_MOUSEMOVE-outside-no-buttons");
			mouse.OnMouseLeave();
		}
		break;
	}
	case WM_RBUTTONUP:
	{
		if (mouseY >= TITLE_BAR_HEIGHT)
		{
			InputEvent event{};
			event.type = InputEvent::Type::MouseButton;
			event.code = 1;
			event.down = false;
			QueueInputEvent(event);
		}

		if (imguiWantsKeyboard.load(std::memory_order_relaxed))
		{
			break;
		}
		const POINTS pt = MAKEPOINTS(lParam);
		mouse.OnRightReleased(pt.x, pt.y);
		// Release mouse if outside of window
		if (pt.x < 0 || pt.x >= width || pt.y < 0 || pt.y >= height)
		{
			TraceReleaseCapture("WM_MOUSEMOVE-outside-no-buttons");
			mouse.OnMouseLeave();
		}
		break;
	}
	case WM_MOUSEWHEEL:
	{
		// Another log
		//spdlog::info("Hello from spdlog!");
		//spdlog::info(winMessageMap(msg, lParam, wParam).c_str());

		InputEvent event{};
		event.type = InputEvent::Type::MouseWheel;
		event.y = static_cast<float>(GET_WHEEL_DELTA_WPARAM(wParam)) /
			static_cast<float>(WHEEL_DELTA);
		QueueInputEvent(event);

		if (imguiWantsMouse.load(std::memory_order_relaxed))
		{
			break;
		}
		const POINTS pt = MAKEPOINTS(lParam);
		const int delta = GET_WHEEL_DELTA_WPARAM(wParam);
		mouse.OnWheelDelta(pt.x, pt.y, delta);
		break;
	}
	case WM_SETCURSOR:
		if (LOWORD(lParam) == HTCLIENT)
		{
			const UINT hitTest = LOWORD(lParam);
			const int requestedCursor =
				imguiMouseCursor.load(std::memory_order_relaxed);

			if (!cursorEnabled)
			{
				HCURSOR previousCursor = ::SetCursor(nullptr);

#if RESIZE_DIAG_ENABLED
				ResizeDiag::LogCursorEvent(
					"WM_SETCURSOR",
					hWnd,
					hitTest,
					requestedCursor,
					false,
					nullptr,
					previousCursor,
					::GetCursor());
#endif

				return TRUE;
			}

			HCURSOR cursor = ::LoadCursor(nullptr, IDC_ARROW);
			switch (static_cast<ImGuiMouseCursor>(requestedCursor))
			{
			case ImGuiMouseCursor_None:
				cursor = nullptr;
				break;
			case ImGuiMouseCursor_TextInput:
				cursor = ::LoadCursor(nullptr, IDC_IBEAM);
				break;
			case ImGuiMouseCursor_ResizeAll:
				cursor = ::LoadCursor(nullptr, IDC_SIZEALL);
				break;
			case ImGuiMouseCursor_ResizeNS:
				cursor = ::LoadCursor(nullptr, IDC_SIZENS);
				break;
			case ImGuiMouseCursor_ResizeEW:
				cursor = ::LoadCursor(nullptr, IDC_SIZEWE);
				break;
			case ImGuiMouseCursor_ResizeNESW:
				cursor = ::LoadCursor(nullptr, IDC_SIZENESW);
				break;
			case ImGuiMouseCursor_ResizeNWSE:
				cursor = ::LoadCursor(nullptr, IDC_SIZENWSE);
				break;
			case ImGuiMouseCursor_Hand:
				cursor = ::LoadCursor(nullptr, IDC_HAND);
				break;
			case ImGuiMouseCursor_NotAllowed:
				cursor = ::LoadCursor(nullptr, IDC_NO);
				break;
			case ImGuiMouseCursor_Arrow:
			default:
				break;
			}

			HCURSOR previousCursor = ::SetCursor(cursor);

#if RESIZE_DIAG_ENABLED
			ResizeDiag::LogCursorEvent(
				"WM_SETCURSOR",
				hWnd,
				hitTest,
				requestedCursor,
				true,
				cursor,
				previousCursor,
				::GetCursor());
#endif

			return TRUE;
		}
#if RESIZE_DIAG_ENABLED
		else
		{
			const UINT hitTest = LOWORD(lParam);
			const UINT mouseMessage = HIWORD(lParam);
			const int requestedCursor =
				imguiMouseCursor.load(std::memory_order_relaxed);
			const HCURSOR currentCursor = ::GetCursor();

			ResizeDiag::Log(
				"Cursor WM_SETCURSOR-NC hwnd=%p hitTest=%u "
				"mouseMsg=%u requested=%d enabled=%d "
				"current=%p currentIsWait=%d",
				hWnd,
				static_cast<unsigned int>(hitTest),
				static_cast<unsigned int>(mouseMessage),
				requestedCursor,
				cursorEnabled ? 1 : 0,
				reinterpret_cast<void*>(currentCursor),
				currentCursor == ::LoadCursor(nullptr, IDC_WAIT) ? 1 : 0);
		}
#endif

		break;

	/************** END MOUSE MESSAGES **************/

	/************** RAW MOUSE MESSAGES **************/
	case WM_INPUT:
	{
		if (!mouse.RawEnabled())
		{
			break;
		}
		UINT size;
		// first get the size of the input data
		if (GetRawInputData(
			reinterpret_cast<HRAWINPUT>(lParam),
			RID_INPUT,
			nullptr,
			&size,
			sizeof(RAWINPUTHEADER)) == -1)
		{
			// bail msg processing if error
			break;
		}
		rawBuffer.resize(size);
		// read in the input data
		if (GetRawInputData(
			reinterpret_cast<HRAWINPUT>(lParam),
			RID_INPUT,
			rawBuffer.data(),
			&size,
			sizeof(RAWINPUTHEADER)) != size)
		{
			// bail msg processing if error
			break;
		}
		// process the raw input data
		auto& ri = reinterpret_cast<const RAWINPUT&>(*rawBuffer.data());
		if (ri.header.dwType == RIM_TYPEMOUSE &&
			(ri.data.mouse.lLastX != 0 || ri.data.mouse.lLastY != 0))
		{
			mouse.OnRawDelta(ri.data.mouse.lLastX, ri.data.mouse.lLastY);
		}
		break;
	}
	/************** END RAW MOUSE MESSAGES **************/

	} // switch

	const LRESULT result = ::DefWindowProc(hWnd, msg, wParam, lParam);

#if RESIZE_DIAG_ENABLED
	if (msg == WM_SETCURSOR && LOWORD(lParam) != HTCLIENT)
	{
		const HCURSOR cursorAfterDefault = ::GetCursor();

		ResizeDiag::Log(
			"Cursor WM_SETCURSOR-POST hwnd=%p hitTest=%u "
			"mouseMsg=%u current=%p currentIsWait=%d",
			hWnd,
			static_cast<unsigned int>(LOWORD(lParam)),
			static_cast<unsigned int>(HIWORD(lParam)),
			reinterpret_cast<void*>(cursorAfterDefault),
			cursorAfterDefault == ::LoadCursor(nullptr, IDC_WAIT) ? 1 : 0);
	}
#endif

	return result;
}


// Window Exception Stuff
std::string Window::Exception::TranslateErrorCode(HRESULT hr) noexcept
{
	char* pMsgBuf = nullptr;
	// Windows will allocate memory for err string and make our pointer point to it
	const DWORD nMsgLen = FormatMessage(
		FORMAT_MESSAGE_ALLOCATE_BUFFER |
		FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
		nullptr, hr, MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
		reinterpret_cast<LPSTR>(&pMsgBuf), 0, nullptr
	);
	// 0 string length returned indicates a failure
	if (nMsgLen == 0)
	{
		return "Unidentified error code";
	}
	// Copy error string from windows-allocated buffer to std::string
	std::string errorString = pMsgBuf;
	// Free windows buffer
	LocalFree(pMsgBuf);
	return errorString;
}


Window::HrException::HrException(int line, const char* file, HRESULT hr) noexcept
	:
	Exception(line, file),
	hr(hr)
{
}

const char* Window::HrException::what() const noexcept
{
	std::ostringstream oss;
	oss << GetType() << std::endl
		<< "[Error Code] 0x" << std::hex << std::uppercase << GetErrorCode()
		<< std::dec << " (" << (unsigned long)GetErrorCode() << ")" << std::endl
		<< "[Description] " << GetErrorDescription() << std::endl
		<< GetOriginString();
	whatBuffer = oss.str();
	return whatBuffer.c_str();
}

const char* Window::HrException::GetType() const noexcept
{
	return "Window Exception";
}

HRESULT Window::HrException::GetErrorCode() const noexcept
{
	return hr;
}

std::string Window::HrException::GetErrorDescription() const noexcept
{
	return Exception::TranslateErrorCode(hr);
}


const char* Window::NoGfxException::GetType() const noexcept
{
	return "Window Exception [No Graphics]";
}