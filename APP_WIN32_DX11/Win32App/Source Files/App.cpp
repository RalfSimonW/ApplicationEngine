#include <Windows.h>
#include <commctrl.h>

#include "App.h"
#include "Melon.h"
#include "Pyramid.h"
#include "Box.h"
#include "Cylinder.h"
#include "Sheet.h"
#include "SkinnedBox.h"
#include "AssTest.h"
#include <algorithm>
#include <functional>
#include "MathBase.h"
#include "Surface.h"
#include "GDIPlusManager.h"

#include "imgui.h"
#include "imgui_impl_win32.h"
#include "imgui_impl_dx11.h"

#include "ResizeDiag.h"

#pragma comment(lib, "Comctl32.lib")

namespace
{
	constexpr UINT_PTR kViewportSubclassId = 0xDA10;
	constexpr UINT_PTR kViewportResizeTimerId = 0xDA11;

	ImGuiViewport* FindViewportForHwnd(HWND hwnd)
	{
		if (ImGui::GetCurrentContext() == nullptr)
			return nullptr;

		ImGuiPlatformIO& platformIO = ImGui::GetPlatformIO();
		for (int i = 0; i < platformIO.Viewports.Size; ++i)
		{
			ImGuiViewport* viewport = platformIO.Viewports[i];
			if (viewport && viewport->PlatformHandle == hwnd)
				return viewport;
		}
		return nullptr;
	}

	static bool IsMainWindowResizeHit(HWND mainHwnd, LPARAM lParam)
	{
		if (!mainHwnd || !IsWindow(mainHwnd))
			return false;

		// WM_NCHITTEST lParam contains screen coordinates.
		const LRESULT hit = DefWindowProc(
			mainHwnd,
			WM_NCHITTEST,
			0,
			lParam);

		switch (hit)
		{
		case HTLEFT:
		case HTRIGHT:
		case HTTOP:
		case HTTOPLEFT:
		case HTTOPRIGHT:
		case HTBOTTOM:
		case HTBOTTOMLEFT:
		case HTBOTTOMRIGHT:
			return true;
		default:
			return false;
		}
	}

	static bool IsDragTraceMessage(UINT msg)
	{
		switch (msg)
		{
		// case WM_NCHITTEST:
		case WM_NCLBUTTONDOWN:
		case WM_NCLBUTTONUP:
		case WM_LBUTTONDOWN:
		case WM_LBUTTONUP:
		case WM_MOUSEMOVE:
		case WM_CAPTURECHANGED:
		case WM_CANCELMODE:
			return true;
		default:
			return false;
		}
	}
#if RESIZE_DIAG_ENABLED
	static void LogDragTrace(const char* stage, HWND hwnd, UINT msg)
	{
		POINT cursor{};
		GetCursorPos(&cursor);

		ResizeDiag::Log(
			"DRAG %s msg=0x%04X hwnd=%p tid=%lu capture=%p screen=(%ld,%ld)",
			stage,
			msg,
			hwnd,
			GetCurrentThreadId(),
			GetCapture(),
			cursor.x,
			cursor.y);
	}
#endif

	LRESULT CALLBACK ViewportSizingProc(
		HWND hWnd,
		UINT uMsg,
		WPARAM wParam,
		LPARAM lParam,
		UINT_PTR subclassId,
		DWORD_PTR refData)
	{
		auto* app = reinterpret_cast<App*>(refData);

#if RESIZE_DIAG_ENABLED 
		if (IsDragTraceMessage(uMsg))
			LogDragTrace("secondary-pre", hWnd, uMsg);
#endif

#if RESIZE_DIAG_ENABLED 
		thread_local HWND sizingLoopHwnd = nullptr;
#endif

		if (uMsg == WM_ERASEBKGND)
		{
			return 1; // The DX11 swap chain supplies the window contents.
		}
		else if (uMsg == WM_ENTERSIZEMOVE)
		{
#if RESIZE_DIAG_ENABLED
			sizingLoopHwnd = hWnd;
#endif
			SetTimer(hWnd, kViewportResizeTimerId, 16, nullptr);
		}
		else if (uMsg == WM_TIMER && wParam == kViewportResizeTimerId)
		{
			// This runs on the render thread inside the native sizing loop.
			app->DoFrame();
			return 0;
		}
		else if (uMsg == WM_EXITSIZEMOVE)
		{
			KillTimer(hWnd, kViewportResizeTimerId);
#if RESIZE_DIAG_ENABLED
			if (sizingLoopHwnd == hWnd)
				sizingLoopHwnd = nullptr;
#endif
		}
		else if (uMsg == WM_NCDESTROY)
		{
			KillTimer(hWnd, kViewportResizeTimerId);
			RemoveWindowSubclass(hWnd, ViewportSizingProc, subclassId);
		}

#if RESIZE_DIAG_ENABLED
		const bool traceCursor = (uMsg == WM_SETCURSOR);
		const bool traceHitTest = (uMsg == WM_NCHITTEST);
		const bool traceCapture = (uMsg == WM_CAPTURECHANGED);

		const HCURSOR cursorBefore =
			(traceCursor || traceCapture) ? ::GetCursor() : nullptr;
		const HWND captureBefore =
			(traceCursor || traceCapture) ? ::GetCapture() : nullptr;

		ImGuiViewport* hitViewport =
			traceHitTest ? FindViewportForHwnd(hWnd) : nullptr;

		const unsigned int viewportFlags = hitViewport
			? static_cast<unsigned int>(hitViewport->Flags)
			: 0u;

		const bool noInputs =
			(viewportFlags &
				static_cast<unsigned int>(ImGuiViewportFlags_NoInputs)) != 0;

		DWORD mainThreadId = 0;
		if (traceHitTest && ImGui::GetCurrentContext() != nullptr)
		{
			ImGuiPlatformIO& platformIO = ImGui::GetPlatformIO();
			if (platformIO.Viewports.Size > 0 &&
				platformIO.Viewports[0] &&
				platformIO.Viewports[0]->PlatformHandle)
			{
				HWND mainHwnd =
					static_cast<HWND>(platformIO.Viewports[0]->PlatformHandle);
				mainThreadId = GetWindowThreadProcessId(mainHwnd, nullptr);
			}
		}

		const auto logSizingDetails = [&](const char* stage)
			{
				if (uMsg == WM_SYSCOMMAND)
				{
					const UINT command = static_cast<UINT>(wParam) & 0xFFF0u;
					if (command == SC_SIZE || command == SC_MOVE)
					{
#if RESIZE_DIAG_ENABLED
						ResizeDiag::Log(
							"ViewportSize %s hwnd=%p tid=%lu msg=WM_SYSCOMMAND command=0x%04X",
							stage,
							hWnd,
							static_cast<unsigned long>(GetCurrentThreadId()),
							static_cast<unsigned int>(command));
#endif
					}
				}
				else if (uMsg == WM_SIZING)
				{
					const RECT* rect = reinterpret_cast<const RECT*>(lParam);
					if (rect)
					{
#if RESIZE_DIAG_ENABLED
						ResizeDiag::Log(
							"ViewportSize %s hwnd=%p tid=%lu msg=WM_SIZING edge=%llu "
							"rect=(%ld,%ld)-(%ld,%ld)",
							stage,
							hWnd,
							static_cast<unsigned long>(GetCurrentThreadId()),
							static_cast<unsigned long long>(wParam),
							rect->left, rect->top, rect->right, rect->bottom);
#endif
					}
				}
				else if ( // sizingLoopHwnd == hWnd &&
					(uMsg == WM_WINDOWPOSCHANGING || uMsg == WM_WINDOWPOSCHANGED))
				{
					const WINDOWPOS* pos = reinterpret_cast<const WINDOWPOS*>(lParam);
					if (pos)
					{
#if RESIZE_DIAG_ENABLED
						ResizeDiag::Log(
							"ViewportSize %s hwnd=%p tid=%lu msg=0x%04X "
							"x=%d y=%d cx=%d cy=%d flags=0x%08X",
							stage,
							hWnd,
							static_cast<unsigned long>(GetCurrentThreadId()),
							static_cast<unsigned int>(uMsg),
							pos->x, pos->y, pos->cx, pos->cy,
							static_cast<unsigned int>(pos->flags));
#endif
					}
				}
			};

#if RESIZE_DIAG_ENABLED
		const bool traceMouseMessage =
			// uMsg == WM_NCHITTEST ||
			uMsg == WM_MOUSEMOVE ||
			uMsg == WM_MOUSELEAVE ||
			uMsg == WM_LBUTTONDOWN ||
			uMsg == WM_LBUTTONUP ||
			uMsg == WM_NCLBUTTONDOWN ||
			uMsg == WM_NCLBUTTONUP ||
			uMsg == WM_CAPTURECHANGED ||
			uMsg == WM_CANCELMODE;

		if (traceMouseMessage)
		{
			ResizeDiag::LogMouseMessage(
				"secondary-pre",
				hWnd,
				uMsg,
				wParam,
				lParam);
		}
#endif

		logSizingDetails("pre");

		switch (uMsg)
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
#if RESIZE_DIAG_ENABLED
			ResizeDiag::LogCaptureMessage(
				"secondary-pre",
				hWnd,
				uMsg,
				wParam,
				lParam);
#endif
			break;
		}
#endif

		const LRESULT result = ::DefSubclassProc(hWnd, uMsg, wParam, lParam);

#if RESIZE_DIAG_ENABLED
		logSizingDetails("post");

		static HWND lastHitTestHwnd = nullptr;
		static LRESULT lastHitTestResult = LONG_MIN;

		if (uMsg == WM_NCHITTEST &&
			(hWnd != lastHitTestHwnd || result != lastHitTestResult))
		{
			lastHitTestHwnd = hWnd;
			lastHitTestResult = result;

			ResizeDiag::Log(
				"HitTestResult hwnd=%p tid=%lu screen=(%d,%d) result=%lld",
				hWnd,
				static_cast<unsigned long>(GetCurrentThreadId()),
				static_cast<int>(static_cast<short>(LOWORD(lParam))),
				static_cast<int>(static_cast<short>(HIWORD(lParam))),
				static_cast<long long>(result));
		}

		if (traceMouseMessage)
		{
			ResizeDiag::LogMouseMessage(
				"secondary-post",
				hWnd,
				uMsg,
				wParam,
				lParam);
		}

		switch (uMsg)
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
#if RESIZE_DIAG_ENABLED
			ResizeDiag::LogCaptureMessage(
				"secondary-post",
				hWnd,
				uMsg,
				wParam,
				lParam);
#endif
			break;
		}

		if (uMsg == WM_EXITSIZEMOVE || uMsg == WM_NCDESTROY)
		{
			if (sizingLoopHwnd == hWnd)
				sizingLoopHwnd = nullptr;
		}

		if (traceCursor)
		{
			const HCURSOR cursorAfter = ::GetCursor();
			const HWND captureAfter = ::GetCapture();
#if RESIZE_DIAG_ENABLED
			ResizeDiag::Log(
				"Secondary WM_SETCURSOR hwnd=%p tid=%lu "
				"hitTest=%u mouseMsg=%u "
				"cursor=%p->%p wait=%d->%d "
				"capture=%p->%p",
				hWnd,
				static_cast<unsigned long>(GetCurrentThreadId()),
				static_cast<unsigned int>(LOWORD(lParam)),
				static_cast<unsigned int>(HIWORD(lParam)),
				reinterpret_cast<void*>(cursorBefore),
				reinterpret_cast<void*>(cursorAfter),
				cursorBefore == ::LoadCursor(nullptr, IDC_WAIT) ? 1 : 0,
				cursorAfter == ::LoadCursor(nullptr, IDC_WAIT) ? 1 : 0,
				captureBefore,
				captureAfter);
#endif
		}
		else if (traceHitTest)
		{
			POINT screen{
				static_cast<short>(LOWORD(lParam)),
				static_cast<short>(HIWORD(lParam))
			};
			POINT client = screen;
			::ScreenToClient(hWnd, &client);

			RECT rect{};
			::GetWindowRect(hWnd, &rect);

			ImGuiViewport* hitViewport = FindViewportForHwnd(hWnd);
			const unsigned int viewportFlags = hitViewport
				? static_cast<unsigned int>(hitViewport->Flags)
				: 0u;
			const unsigned int viewportId = hitViewport
				? static_cast<unsigned int>(hitViewport->ID)
				: 0u;
			const bool noInputs =
				(viewportFlags &
					static_cast<unsigned int>(ImGuiViewportFlags_NoInputs)) != 0;

			DWORD mainThreadId = 0;
			if (ImGui::GetCurrentContext() != nullptr)
			{
				ImGuiPlatformIO& platformIO = ImGui::GetPlatformIO();
				if (platformIO.Viewports.Size > 0 &&
					platformIO.Viewports[0] &&
					platformIO.Viewports[0]->PlatformHandle)
				{
					HWND mainHwnd =
						static_cast<HWND>(platformIO.Viewports[0]->PlatformHandle);
					mainThreadId = GetWindowThreadProcessId(mainHwnd, nullptr);
				}
			}

			// Emit the first hit-test record, then only log changes.
			static thread_local bool havePrevious = false;
			static thread_local HWND previousHwnd = nullptr;
			static thread_local unsigned int previousFlags = 0;
			static thread_local unsigned int previousViewportId = 0;
			static thread_local DWORD previousMainThreadId = 0;
			static thread_local LRESULT previousResult = 0;

			const bool changed =
				!havePrevious ||
				hWnd != previousHwnd ||
				viewportFlags != previousFlags ||
				viewportId != previousViewportId ||
				mainThreadId != previousMainThreadId ||
				result != previousResult;

			if (changed)
			{
#if RESIZE_DIAG_ENABLED
				ResizeDiag::Log(
					"Secondary WM_NCHITTEST hwnd=%p tid=%lu mainTid=%lu "
					"viewportId=%u flags=0x%08X noInputs=%d "
					"screen=(%d,%d) client=(%d,%d) "
					"rect=(%ld,%ld)-(%ld,%ld) result=%lld",
					hWnd,
					static_cast<unsigned long>(GetCurrentThreadId()),
					static_cast<unsigned long>(mainThreadId),
					viewportId,
					viewportFlags,
					noInputs ? 1 : 0,
					static_cast<int>(screen.x),
					static_cast<int>(screen.y),
					static_cast<int>(client.x),
					static_cast<int>(client.y),
					static_cast<long>(rect.left),
					static_cast<long>(rect.top),
					static_cast<long>(rect.right),
					static_cast<long>(rect.bottom),
					static_cast<long long>(result));
#endif

				previousHwnd = hWnd;
				previousFlags = viewportFlags;
				previousViewportId = viewportId;
				previousMainThreadId = mainThreadId;
				previousResult = result;
				havePrevious = true;
			}
		}
#endif

		if (uMsg == WM_NCHITTEST &&
			result == HTTRANSPARENT &&
			ImGui::GetCurrentContext() != nullptr)
		{
			ImGuiViewport* viewport = FindViewportForHwnd(hWnd);

			if (viewport != nullptr &&
				viewport != ImGui::GetMainViewport() &&
				(viewport->Flags & ImGuiViewportFlags_NoInputs) != 0)
			{
				ImGuiViewport* mainViewport = ImGui::GetMainViewport();
				HWND mainHwnd = mainViewport
					? static_cast<HWND>(mainViewport->PlatformHandle)
					: nullptr;

				if (IsMainWindowResizeHit(mainHwnd, lParam))
				{
#if RESIZE_DIAG_ENABLED
					ResizeDiag::Log(
						"HitTest override preserved HTTRANSPARENT "
						"for main resize edge secondaryHwnd=%p mainHwnd=%p",
						hWnd,
						mainHwnd);
#endif
					return HTTRANSPARENT;
				}

#if RESIZE_DIAG_ENABLED
				ResizeDiag::Log(
					"HitTest override hwnd=%p result=HTTRANSPARENT->HTCLIENT "
					"viewportId=%u flags=0x%08X",
					hWnd,
					static_cast<unsigned int>(viewport->ID),
					static_cast<unsigned int>(viewport->Flags));
#endif
				return HTCLIENT;
			}
		}


		return result;

	}
}

namespace dx = DirectX;

GDIPlusManager gdipm;


App::App(const std::string& commandLine) : commandLine(commandLine), wnd(1920, 1200, "To Texture")
{
}

App::~App()
{
}

void App::DoFrame()
{
#if RESIZE_DIAG_ENABLED
	using Clock = std::chrono::steady_clock;
	const auto frameStart = Clock::now();
	const uint64_t session = ResizeDiag::ActiveMeasurementSession();

	const auto elapsedUs = [](Clock::time_point start)
		{
			return static_cast<unsigned long long>(
				std::chrono::duration_cast<std::chrono::microseconds>(
					Clock::now() - start
				).count()
				);
		};
#endif

#if RESIZE_DIAG_ENABLED
	const auto inputStart = Clock::now();
#endif

	wnd.ApplyPendingResize();
	wnd.ApplyQueuedInputToImGui();

#if RESIZE_DIAG_ENABLED
	const auto inputQueueUs = elapsedUs(inputStart);
#endif

	const auto dt = timer.Mark() * speed_factor;

#if RESIZE_DIAG_ENABLED
	const auto graphicsBeginStart = Clock::now();
#endif

	wnd.Gfx().Begin();

#if RESIZE_DIAG_ENABLED
	const auto graphicsBeginUs = elapsedUs(graphicsBeginStart);
	const auto mainResizeUs = wnd.Gfx().LastMainResizeDurationUs();
	const auto sceneApplyUs = wnd.Gfx().LastSceneResizeDurationUs();
	const auto gpuQueryPollUs = wnd.Gfx().LastGpuQueryPollDurationUs();
	const bool sceneApplyCalled = wnd.Gfx().LastSceneResizeCalled();

	// Graphics::Begin includes resize work and GPU-query polling.
	// Subtract both so GraphicsBeginOther is the remaining time.
	const auto accountedBeginUs =
		mainResizeUs + sceneApplyUs + gpuQueryPollUs;

	const auto graphicsBeginOtherUs =
		graphicsBeginUs > accountedBeginUs
		? graphicsBeginUs - accountedBeginUs
		: 0;
#endif

#if RESIZE_DIAG_ENABLED
	const auto sceneSetupStart = Clock::now();
#endif
	wnd.Gfx().SetCamera(cam.GetMatrix());
	light->Bind(wnd.Gfx(), cam.GetMatrix());
#if RESIZE_DIAG_ENABLED
	const auto sceneSetupUs = elapsedUs(sceneSetupStart);
	const auto sceneStart = Clock::now();
#endif

	UpdateScene(dt);
	DrawScene();

#if RESIZE_DIAG_ENABLED
	const auto renderSceneUs = elapsedUs(sceneStart);
	const auto imguiBuildStart = Clock::now();
#endif

	SpawnSimulationWindow();
	cam.SpawnControlWindow();
	light->SpawnControlWindow();
	SpawnBoxWindowManagerWindow();
	SpawnBoxWindows();
	wnd.PublishImGuiCaptureState();

#if RESIZE_DIAG_ENABLED
	const auto imguiBuildUs = elapsedUs(imguiBuildStart);
#endif

	wnd.Gfx().End();

#if RESIZE_DIAG_ENABLED
	const auto viewportCallbacksStart = Clock::now();
#endif

	InstallViewportSizingCallbacks();

#if RESIZE_DIAG_ENABLED
	const auto viewportCallbacksUs = elapsedUs(viewportCallbacksStart);
#endif

#if RESIZE_DIAG_ENABLED
	if (session != 0)
	{
		const auto frameUs = elapsedUs(frameStart);

		ResizeDiag::RecordFrameTimingMulti(
			session,
			frameUs,
			wnd.Gfx().LastPresentDurationUs(),
			sceneApplyUs,
			mainResizeUs,
			inputQueueUs,
			gpuQueryPollUs,
			graphicsBeginOtherUs,
			sceneSetupUs,
			renderSceneUs,
			imguiBuildUs,
			wnd.Gfx().LastMainDrawDurationUs(),
			wnd.Gfx().LastPlatformWindowsDurationUs(),
			viewportCallbacksUs,
			sceneApplyCalled
		);
	}
#endif
}

void App::SpawnSimulationWindow() noexcept
{
	static char buffer[1024];
	if (ImGui::Begin("Simulation Speed"))
	{
		ImGui::SliderFloat("Speed Factor", &speed_factor, 0.0f, 6.0f, "%.4f", ImGuiSliderFlags_Logarithmic);

		// OutputDebugString(("App::SpawnSimulationWindow (spacebar pressed): " + std::to_string(wnd.kbd.KeyIsPressed(VK_SPACE)) + "\n").c_str());

		ImGui::Text("%.3f ms/frame (%.1f FPS)", 1000.0f / ImGui::GetIO().Framerate, ImGui::GetIO().Framerate);
		ImGui::Text("Status: %s", wnd.kbd.KeyIsPressed(VK_SPACE) ? "PAUSED" : "RUNNING (hold spacebar to pause)");
		ImGui::InputText("Some input text", buffer, sizeof(buffer));
	}
	ImGui::End();
}

void App::SpawnBoxWindowManagerWindow() noexcept
{
	if (ImGui::Begin("Boxes"))
	{
		using namespace std::string_literals;
		const auto preview = comboBoxIndex ? std::to_string(*comboBoxIndex) : "Choose a box..."s;
		if (ImGui::BeginCombo("Box Number", preview.c_str()))
		{
			for (int i = 0; i < boxes.size(); i++)
			{
				bool selected = false;
				if (comboBoxIndex.has_value())
				{
					selected = *comboBoxIndex == i;
				}
				if (ImGui::Selectable(std::to_string(i).c_str(), selected))
				{
					comboBoxIndex = i;
				}
				if (selected)
				{
					ImGui::SetItemDefaultFocus();
				}
			}
			ImGui::EndCombo();
		}
		if (ImGui::Button("Spawn Control Window") && comboBoxIndex)
		{
			boxControlIds.insert(*comboBoxIndex);
			comboBoxIndex.reset();
		}
	}
	ImGui::End();
}

void App::SpawnBoxWindows() noexcept
{
	for (auto i = boxControlIds.begin(); i != boxControlIds.end(); )
	{
		if (!boxes[*i]->SpawnControlWindow(*i, wnd.Gfx()))
		{
			i = boxControlIds.erase(i);
		}
		else
		{
			i++;
		}
	}
}

void App::InitializeRenderResources()
{
	imgui = std::make_unique<ImguiManager>();
	wnd.InitializeGraphics();

	light = std::make_unique<PointLight>(wnd.Gfx());
	nano = std::make_unique<Model>(
		wnd.Gfx(),
		"Models\\nano_textured\\nanosuit.obj"
	);

	// Move the existing local Factory class definition here unchanged.
	class Factory
	{
	public:
		Factory(Graphics& gfx)
			:
			gfx(gfx)
		{
		}
		std::unique_ptr<Drawable> operator()()
		{
			const DirectX::XMFLOAT3 mat = { cdist(rng),cdist(rng),cdist(rng) };

			switch (sdist(rng))
			{
			case 0:
				return std::make_unique<Box>(
					gfx, rng, adist, ddist,
					odist, rdist, bdist, mat
				);
			case 1:
				return std::make_unique<Cylinder>(
					gfx, rng, adist, ddist, odist,
					rdist, bdist, tdist
				);
			case 2:
				return std::make_unique<Pyramid>(
					gfx, rng, adist, ddist, odist,
					rdist, tdist
				);
			case 3:
				return std::make_unique<SkinnedBox>(
					gfx, rng, adist, ddist,
					odist, rdist
				);
			case 4:
				return std::make_unique<AssTest>(
					gfx, rng, adist, ddist,
					odist, rdist, mat, 1.5f
				);
			default:
				assert(false && "impossible drawable option in factory");
				return {};
			}
		} // operator()
	private:
		Graphics& gfx;
		std::mt19937 rng{ std::random_device{}() };
		std::uniform_int_distribution<int> sdist{ 0,4 };

		std::uniform_real_distribution<float> adist{ 0.0f,PI * 2.0f };
		std::uniform_real_distribution<float> ddist{ 0.0f,PI * 0.5f };
		std::uniform_real_distribution<float> odist{ 0.0f,PI * 0.08f };
		std::uniform_real_distribution<float> rdist{ 6.0f,20.0f };
		std::uniform_real_distribution<float> bdist{ 0.4f,3.0f };
		std::uniform_real_distribution<float> cdist{ 0.0f,1.0f };
		std::uniform_int_distribution<int> tdist{ 3,30 };
		std::uniform_int_distribution<int> latdist{ 5,20 };
		std::uniform_int_distribution<int> longdist{ 10,40 };
		std::uniform_int_distribution<int> typedist{ 0, 2 };
	}; // Factory

	drawables.reserve(nDrawables);
	std::generate_n(
		std::back_inserter(drawables),
		nDrawables,
		Factory{ wnd.Gfx() }
	);

	for (auto& pd : drawables)
	{
		if (auto pb = dynamic_cast<Box*>(pd.get()))
		{
			boxes.push_back(pb);
		}
	}

	wnd.Gfx().SetProjection(
		dx::XMMatrixPerspectiveLH(1.0f, 9.0f / 16.0f, 0.5f, 40.0f)
	);
}

void App::ShutdownRenderResources()
{
	boxes.clear();       // Non-owning pointers; clear before their objects.
	drawables.clear();
	nano.reset();
	light.reset();

	wnd.ShutdownGraphics();
	imgui.reset();
}

void App::RenderThreadMain()
{

#if RESIZE_DIAG_ENABLED
	ResizeDiag::renderThreadId.store(
		GetCurrentThreadId(),
		std::memory_order_release);
#endif

	try
	{
		InitializeRenderResources();
		renderInitPromise.set_value();
	}
	catch (...)
	{
		const auto error = std::current_exception();
		ShutdownRenderResources();
		renderInitPromise.set_exception(error);
		return;
	}

	while (!renderStop.load(std::memory_order_acquire))
	{
		MSG msg{};
		while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE))
		{
			if (msg.message == WM_QUIT)
			{
				renderStop.store(true, std::memory_order_release);
				break;
			}

			TranslateMessage(&msg);
			DispatchMessageW(&msg);
		}

		if (renderStop.load(std::memory_order_acquire))
			break;

		DoFrame();
	}

	ShutdownRenderResources();
}

void App::InstallViewportSizingCallbacks()
{
	if (ImGui::GetCurrentContext() == nullptr)
		return;

	ImGuiPlatformIO& platformIO = ImGui::GetPlatformIO();

	// Viewport 0 is the main window, owned by the UI thread.
	for (int i = 1; i < platformIO.Viewports.Size; ++i)
	{
		ImGuiViewport* viewport = platformIO.Viewports[i];
		if (viewport == nullptr || viewport->PlatformHandle == nullptr)
			continue;

		HWND hwnd = static_cast<HWND>(viewport->PlatformHandle);

		DWORD_PTR existingRefData = 0;

		if (!GetWindowSubclass(
			hwnd,
			ViewportSizingProc,
			kViewportSubclassId,
			&existingRefData))
		{
			const BOOL attached = SetWindowSubclass(
				hwnd,
				ViewportSizingProc,
				kViewportSubclassId,
				reinterpret_cast<DWORD_PTR>(this));

#if RESIZE_DIAG_ENABLED
			ResizeDiag::Log(
				"Viewport subclass attach hwnd=%p viewportId=%u success=%d",
				hwnd,
				static_cast<unsigned int>(viewport->ID),
				attached ? 1 : 0);
#endif
		}

	}
}

void App::UpdateScene(float dt)
{
	// Render geometry
	for (auto& d : drawables)
	{
		d->Update(wnd.kbd.KeyIsPressed(VK_SPACE) ? 0.0f : dt); // No update while SPACE is pressed
	}
}

void App::DrawScene()
{
	// Render geometry
	for (auto& d : drawables)
	{
		d->Draw(wnd.Gfx());
	}

	light->Draw(wnd.Gfx());
}

void App::ShowModelWindow()
{
	if (ImGui::Begin("Model"))
	{
		using namespace std::string_literals;

		ImGui::Text("Orientation");
		ImGui::SliderAngle("Roll", &pos.roll, -180.0f, 180.0f);
		ImGui::SliderAngle("Pitch", &pos.pitch, -180.0f, 180.0f);
		ImGui::SliderAngle("Yaw", &pos.yaw, -180.0f, 180.0f);

		ImGui::Text("Position");
		ImGui::SliderFloat("X", &pos.x, -20.0f, 20.0f);
		ImGui::SliderFloat("Y", &pos.y, -20.0f, 20.0f);
		ImGui::SliderFloat("Z", &pos.z, -20.0f, 20.0f);
	}
	ImGui::End();
}

void App::ShowImguiDemoWindow()
{
	if (showDemoWindow)
	{
		ImGui::ShowDemoWindow(&showDemoWindow);
	}
}

void App::ShowRawInputWindow()
{
	while (const auto d = wnd.mouse.ReadRawDelta())
	{
		x += d->x;
		y += d->y;
	}
	if (ImGui::Begin("Raw Input"))
	{
		ImGui::Text("Tally: (%d,%d)", x, y);
		ImGui::Text("Cursor: %s", wnd.CursorEnabled() ? "enabled" : "disabled");
	}
	ImGui::End();
}

int App::Go()
{
#if RESIZE_DIAG_ENABLED
	ResizeDiag::uiThreadId.store(
		GetCurrentThreadId(),
		std::memory_order_release);
#endif

	auto renderReady = renderInitPromise.get_future();

	renderStop.store(false, std::memory_order_release);
	renderThread = std::thread(&App::RenderThreadMain, this);

	try
	{
		renderReady.get();
	}
	catch (...)
	{
		if (renderThread.joinable())
		{
			renderThread.join();
		}
		throw;
	}

	for (;;)
	{
		if (const auto ecode = Window::ProcessMessages())
		{
			renderStop.store(true, std::memory_order_release);

			if (renderThread.joinable())
			{
				renderThread.join();
			}

			return *ecode;
		}

		::WaitMessage();
	}
}
