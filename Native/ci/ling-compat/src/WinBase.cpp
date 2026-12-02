#include "pch.h"
#include "../include/WinBase.h"
#include "../include/Node.h"
#include "../include/ScrollerBox.h"
#include "../include/App.h"
#include "../include/D2D.h"

namespace Ling {
	WinBase::WinBase() :compositor{ Composition::Compositor() }
	{
		App::get()->windows.push_back(this);
		dpi = static_cast<float>(GetDpiForSystem()) / 96.f;
	}

	// 进程里一个窗口都不剩时，图形设备没有任何用处 —— 连同显卡驱动在本进程里的那份分配一起
	// 还给系统。下次建窗口时 D2D::get() 会自动重建，代价是第一帧多几十毫秒
	WinBase::~WinBase()
	{
		// body 和 winTarget 是本类的成员，按语言规则要等这个函数体跑完才析构，而它们持有由
		// D2D 设备造出来的合成表面 —— 得先显式放掉，下面销毁设备才真的能把内存还回去。
		// 派生类的成员（位图、画刷等）已经在进入本函数之前析构完了，不用管
		winTarget = nullptr;
		body.reset();
		auto app = App::get();
		if (!app) return; //进程退出后的静态析构：单例和 COM 套间都没了，别再往上打电话
		std::erase(app->windows, this);
		if (app->windows.empty()) D2D::dispose();
	}

	void WinBase::disableWinAnimation()
	{
		BOOL attrib = TRUE;
		DwmSetWindowAttribute(hwnd, DWMWA_TRANSITIONS_FORCEDISABLED, &attrib, sizeof(attrib));
	}

	void WinBase::disableBorderRadius()
	{
		DWM_WINDOW_CORNER_PREFERENCE preference = DWMWCP_DONOTROUND;
		DwmSetWindowAttribute( hwnd, DWMWA_WINDOW_CORNER_PREFERENCE, &preference, sizeof(preference));
	}

	void WinBase::show()
	{
		ShowWindow(hwnd, SW_SHOW);
	}

	void WinBase::hide()
	{
		ShowWindow(hwnd, SW_HIDE);
	}

	void WinBase::close()
	{
		DestroyWindow(hwnd);
	}

	void WinBase::minimize()
	{
		ShowWindow(hwnd, SW_MINIMIZE);
	}

	void WinBase::maximize()
	{
		ShowWindow(hwnd, SW_MAXIMIZE);
	}

	void WinBase::restore()
	{
		ShowWindow(hwnd, SW_RESTORE);
	}

	void WinBase::refresh()
	{
		isDirty = true;
		InvalidateRect(hwnd, nullptr, FALSE);
	}

	void WinBase::enableShadow()
	{
		if (!hwnd) return;
		// 带系统原生标题栏（WS_OVERLAPPEDWINDOW / WS_CAPTION）的窗口自带 DWM 阴影与边框；
		// 再调 DwmExtendFrameIntoClientArea({1,1,1,1}) + DWMWA_ALLOW_NCPAINT 会在标题栏下方产生 1px 玻璃接缝。
		if ((GetWindowLongPtr(hwnd, GWL_STYLE) & WS_CAPTION) == WS_CAPTION) return;
		MARGINS margins = { 1,1,1,1 };
		DwmExtendFrameIntoClientArea(hwnd, &margins);
		int value = 2;
		DwmSetWindowAttribute(hwnd, DWMWA_NCRENDERING_POLICY, &value, sizeof(value));
		DwmSetWindowAttribute(hwnd, DWMWA_ALLOW_NCPAINT, &value, sizeof(value));
	}

	void WinBase::setTimer(UINT elapse, UINT id)
	{
		if (!hwnd) return;
		SetTimer(hwnd, WM_APP + id, elapse, nullptr);
	}

	void WinBase::killTimer(UINT id)
	{
		if (!hwnd) return;
		KillTimer(hwnd, WM_APP + id);
	}

	void WinBase::setTitle(const std::wstring& title)
	{
		this->title = title;
		if (hwnd) {
			SetWindowText(hwnd, title.data());
		}
	}

	void WinBase::setSize(float w, float h)
	{
		this->w = w * dpi;
		this->h = h * dpi;
		if (hwnd) {
			SetWindowPos(hwnd, nullptr, 0, 0, int(this->w), int(this->h), SWP_NOMOVE | SWP_NOZORDER | SWP_NOREDRAW);
		}
	}

	void WinBase::setPosition(int x, int y)
	{
		this->x = x;
		this->y = y;
		if (hwnd) {
			SetWindowPos(hwnd, nullptr, x, y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOREDRAW);
		}
	}

	void WinBase::setCenter()
	{
		RECT workArea;
		SystemParametersInfo(SPI_GETWORKAREA, 0, &workArea, 0);
		int workWidth = workArea.right - workArea.left;
		int workHeight = workArea.bottom - workArea.top;
		// 工作区左上角偏移（处理多显示器时主屏可能不在 (0,0) 的情况）
		int workLeft = workArea.left;
		int workTop = workArea.top;
		// w/h 现在是物理像素，直接与屏幕坐标做算术
		auto x = workLeft + static_cast<int>((workWidth - w) / 2);
		auto y = workTop + static_cast<int>((workHeight - h) / 2);
		setPosition(x, y);
	}

	void WinBase::layout()
	{
		// body 是根节点，尺寸完全由窗口物理尺寸决定 —— 直接设给 yoga，不走 Node::setSize （那会把 w/h 当成逻辑值再乘一遍 dpi，导致翻倍）
		YGNodeStyleSetWidth(body->node, w);
		YGNodeStyleSetHeight(body->node, h);
		YGNodeCalculateLayout(body->node, w, h, YGDirectionLTR);
		body->layout();
	}

	void WinBase::setMinSize(float w, float h)
	{
		minW = w * dpi;
		minH = h * dpi;
	}

	std::wstring WinBase::openFileDialog(std::span<const COMDLG_FILTERSPEC> filter)
	{
		ComPtr<IFileOpenDialog> fileOpen;
		auto hr = CoCreateInstance(CLSID_FileOpenDialog, NULL, CLSCTX_ALL, IID_IFileOpenDialog, reinterpret_cast<void**>(fileOpen.GetAddressOf()));
		if (FAILED(hr)) return L"";
		hr = fileOpen->SetFileTypes(static_cast<UINT>(filter.size()), filter.data());
		if (FAILED(hr)) return L"";
		hr = fileOpen->Show(hwnd);
		if (FAILED(hr)) return L"";
		ComPtr<IShellItem> pItem;
		hr = fileOpen->GetResult(&pItem);
		if (FAILED(hr)) return L"";
		PWSTR pszFilePath = nullptr;
		hr = pItem->GetDisplayName(SIGDN_FILESYSPATH, &pszFilePath);
		if (FAILED(hr)) return L"";
		std::wstring result{ pszFilePath };
		CoTaskMemFree(pszFilePath);
		return result;
	}

	void WinBase::createNativeWindow(DWORD exStyle, DWORD style)
	{
		auto hIns = GetModuleHandle(nullptr);
		auto cls = getWinClsName(hIns);
		// 带系统原生标题栏的窗口（WinSetting / WinImageEdit）不能加 WS_EX_NOREDIRECTIONBITMAP：
		// 去掉重定向位图会让 User32/UxTheme 无法绘制标题栏底色、应用图标与标题文字，顶部只剩纯黑条 + DWM 三键。
		// DirectComposition 目标（Layer 2）始终合成在 HWND GDI 客户区之上并裁剪在客户区内，不影响原生标题栏。
		const bool hasNativeCaption = (style & WS_CAPTION) == WS_CAPTION;
		const DWORD finalExStyle = hasNativeCaption ? exStyle : (WS_EX_NOREDIRECTIONBITMAP | exStyle);
		hwnd = CreateWindowEx(finalExStyle, cls.data(), title.data(), style, x, y, static_cast<int>(w), static_cast<int>(h), NULL, NULL, hIns, NULL);
		SetWindowLongPtr(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
		if (hasNativeCaption && hwnd) {
			// CreateWindowEx 的初始 WM_SIZE 在 GWLP_USERDATA 挂载前发出；
			// 这里同步客户区物理尺寸，保证首帧 layout() 与后续 WM_SIZE 口径一致、底部不裁切。
			RECT rc{};
			if (GetClientRect(hwnd, &rc) && rc.right > rc.left && rc.bottom > rc.top) {
				w = static_cast<float>(rc.right - rc.left);
				h = static_cast<float>(rc.bottom - rc.top);
			}
		}
		auto interop = compositor.as<ABI::Windows::UI::Composition::Desktop::ICompositorDesktopInterop>();
		auto r = reinterpret_cast<ABI::Windows::UI::Composition::Desktop::IDesktopWindowTarget**>(winrt::put_abi(winTarget));
		interop->CreateDesktopWindowTarget(hwnd, false, r);
		body = std::unique_ptr<Node>(new Node(this));
		winTarget.Root(body->visual);
		onCreated();
		layout();
	}

	LRESULT WinBase::borderHitTest(const POINT pt)
	{
		int border = static_cast<int>(4 * dpi);
		bool onLeft = pt.x >= 0 && pt.x < border;
		bool onRight = pt.x <= w && pt.x >= w - border;
		bool onTop = pt.y >= 0 && pt.y < border;
		bool onBottom = pt.y <= h && pt.y >= h - border;
		if (onTop && onLeft)  return HTTOPLEFT;
		if (onTop && onRight) return HTTOPRIGHT;
		if (onBottom && onLeft)  return HTBOTTOMLEFT;
		if (onBottom && onRight) return HTBOTTOMRIGHT;
		if (onLeft)   return HTLEFT;
		if (onRight)  return HTRIGHT;
		if (onTop)    return HTTOP;
		if (onBottom) return HTBOTTOM;
		return HTCLIENT;
	}

	void WinBase::onMinMaxInfo(MINMAXINFO* mmi)
	{
		// 原生标题栏窗口交由系统按当前显示器计算最大化尺寸（自动扣掉隐形边框）；
		// 仅无边框 WS_POPUP 窗口需要手工对齐 SPI_GETWORKAREA。
		if (!hwnd || (GetWindowLongPtr(hwnd, GWL_STYLE) & WS_CAPTION) != WS_CAPTION) {
			RECT workAreaRect;
			BOOL getWorkAreaSuccess = SystemParametersInfo(SPI_GETWORKAREA, 0, &workAreaRect, 0);
			(void)getWorkAreaSuccess;
			mmi->ptMaxPosition.x = workAreaRect.left;
			mmi->ptMaxPosition.y = workAreaRect.top;
			mmi->ptMaxSize.x = workAreaRect.right - workAreaRect.left;
			mmi->ptMaxSize.y = workAreaRect.bottom - workAreaRect.top;
		}
		mmi->ptMinTrackSize.x = static_cast<LONG>(minW);
		mmi->ptMinTrackSize.y = static_cast<LONG>(minH);
	}

	std::wstring& WinBase::getWinClsName(HINSTANCE hIns)
	{
		static std::wstring clsName = [&hIns] {
			WNDCLASSEXW wcex{};
			wcex.cbSize = sizeof(WNDCLASSEX);
			wcex.style = CS_HREDRAW | CS_VREDRAW;
			wcex.lpfnWndProc = &WinBase::winProc;
			wcex.hInstance = hIns;
			wcex.hCursor = LoadCursor(nullptr, IDC_ARROW);
			wcex.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
			wcex.lpszMenuName = nullptr;
			wcex.lpszClassName = L"Ling";
			wcex.hIcon = LoadIcon(wcex.hInstance, MAKEINTRESOURCE(1));
			wcex.hIconSm = LoadIcon(wcex.hInstance, MAKEINTRESOURCE(1));
			//wcex.hIcon = LoadIcon(nullptr, IDI_APPLICATION);
			//wcex.hIconSm = LoadIcon(nullptr, IDI_APPLICATION);
			ATOM atom = RegisterClassEx(&wcex);
			if (atom == 0) {
				assert("RegisterClassEx failed");
			}
			return wcex.lpszClassName;
			}();
		return clsName;
	}

	LRESULT WinBase::winProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
	{
		auto self = reinterpret_cast<WinBase*>(GetWindowLongPtr(hwnd, GWLP_USERDATA));
		if (!self) {
			return DefWindowProc(hwnd, msg, wParam, lParam);
		}
		else if (msg == WM_ERASEBKGND) {
			return 1;
		}
		else if (msg == WM_PAINT) {
			return self->paint();
		}
		else if (msg == WM_SHOWWINDOW) {
			if (wParam == TRUE && (GetWindowLongPtr(hwnd, GWL_STYLE) & WS_CAPTION) != WS_CAPTION) {
				return 1;
			}
		}
		else if (msg == WM_NCHITTEST) {
			// 原生标题栏窗口先交给 DefWindowProc 处理标题栏拖动/最小化/最大化/关闭/顶部缩放等非客户区命中，
			// 落在客户区（HTCLIENT）时再交给子类 onHitTest。
			if ((GetWindowLongPtr(hwnd, GWL_STYLE) & WS_CAPTION) == WS_CAPTION) {
				const LRESULT hit = DefWindowProc(hwnd, msg, wParam, lParam);
				if (hit != HTCLIENT) return hit;
			}
			return self->onHitTest({ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) });
		}
		else if (msg == WM_SETCURSOR) {
			if (LOWORD(lParam) == HTCLIENT) return self->setCursor();
		}
		else if (msg == WM_RBUTTONDOWN) {
			self->onMouseDown(POINT{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) }, true);
			return 0;
		}
		else if (msg == WM_RBUTTONUP) {
			self->onMouseUp(POINT{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) }, true);
			return 0;
		}
		else if (msg == WM_LBUTTONDOWN) {
			self->onMouseDown(POINT{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) }, false);
			return 0;
		}
		else if (msg == WM_LBUTTONUP) {
			self->onMouseUp(POINT{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) }, false);
			return 0;
		}
		else if (msg == WM_MBUTTONDOWN) {
			self->onMouseMiddleDown(POINT{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) });
			return 0;
		}
		else if (msg == WM_MBUTTONUP) {
			self->onMouseMiddleUp(POINT{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) });
			return 0;
		}
		else if (msg == WM_CAPTURECHANGED) {
			self->onCaptureLost();
		}
		else if (msg == WM_MOUSEMOVE) {
			self->mouseMove({ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) });
		}
		else if (msg == WM_MOUSELEAVE) {
			self->mouseLeave();
		}
		else if (msg == WM_MOUSEWHEEL) {
			self->mouseWheel(wParam, lParam);
		}
		else if (msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN) {
			self->onKeyDown((UINT)wParam);
		}
		else if (msg == WM_KEYUP || msg == WM_SYSKEYUP) {
			self->onKeyUp((UINT)wParam);
		}
		else if (msg == WM_HOTKEY) {
			// CaptureEsc 通过 RegisterHotKey(hwnd, 1, 0, VK_ESCAPE) 接管截图/贴图期间的全局 ESC；
			// 系统命中全局热键后只投递 WM_HOTKEY 而不再发 WM_KEYDOWN，必须在此转发给 onKeyDown。
			const UINT vk = static_cast<UINT>(HIWORD(lParam));
			if (vk != 0) self->onKeyDown(vk);
			return 0;
		}
		// 以下四条都不吞消息，继续交给 DefWindowProc：
		// WM_CHAR 由 WM_KEYDOWN 经 TranslateMessage 派生，IME 的组字结果也走这里；
		// 拦下 WM_IME_STARTCOMPOSITION 会让输入法失去默认的组字窗口行为。
		else if (msg == WM_CHAR) {
			self->onChar((UINT)wParam);
		}
		else if (msg == WM_IME_STARTCOMPOSITION) {
			self->onIME();
		}
		else if (msg == WM_SETFOCUS) {
			self->onFocus();
		}
		else if (msg == WM_KILLFOCUS) {
			self->onBlur();
		}
		else if (msg == WM_TIMER) {
			self->onTimer((UINT)(wParam - WM_APP));
		}
		else if (msg == WM_DPICHANGED) {
			self->dpiChange(wParam, lParam);
		}
		else if (msg == WM_SIZE) {
			self->sizeChange(wParam, lParam);
			return 0;
		}
		else if (msg == WM_MOVE) {
			self->posChange({ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) });
		}
		else if (msg == WM_GETMINMAXINFO) {
			self->onMinMaxInfo((PMINMAXINFO)lParam);
		}
		else if (msg == WM_DESTROY) {
			self->onDestroy();
		}
		return DefWindowProc(hwnd, msg, wParam, lParam);
	}

	BOOL WinBase::setCursor()
	{
		bool flag{ false };
		onCursor(&flag);
		if (flag) return TRUE;
		SetCursor(LoadCursor(nullptr, IDC_ARROW));
		return TRUE;
	}

	void WinBase::mouseMove(POINT pos)
	{
		if (!isMouseIn) {
			isMouseIn = true;
			TRACKMOUSEEVENT tme{ sizeof(TRACKMOUSEEVENT) };
			tme.dwFlags = TME_LEAVE;
			tme.hwndTrack = hwnd;
			TrackMouseEvent(&tme);
		}
		onMouseMove(pos);
	}

	void WinBase::mouseLeave()
	{
		isMouseIn = false;
		onMouseMove(POINT{ INT_MAX, INT_MAX });
	}

	void WinBase::mouseWheel(WPARAM wParam, LPARAM lParam)
	{
		POINT pt{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
		ScreenToClient(hwnd, &pt);
		auto delta{ (short)HIWORD(wParam) };
		auto space = (delta / (float)WHEEL_DELTA) * 60.f * dpi;
		onMouseWheel(pt, space);
	}

	void WinBase::dpiChange(WPARAM wParam, LPARAM lParam)
	{
		const UINT newDPI = HIWORD(wParam);
		dpi = newDPI / 96.f;
		body->applyDpiChange();
		onDpiChanged();
		if (keepGeometryOnDpiChange()) return;
		RECT* prcNewWindow = reinterpret_cast<RECT*>(lParam);
		const int newW = prcNewWindow->right - prcNewWindow->left;
		const int newH = prcNewWindow->bottom - prcNewWindow->top;
		SetWindowPos(hwnd, nullptr, prcNewWindow->left, prcNewWindow->top, newW, newH, SWP_NOZORDER | SWP_NOACTIVATE);
	}

	void WinBase::sizeChange(WPARAM wParam, LPARAM lParam)
	{
		if (wParam == SIZE_MINIMIZED) {
			mouseMove(POINT{INT_MAX,INT_MAX});
			onMinimize();
			return;
		}
		if (wParam == SIZE_MAXIMIZED) {
			isMaximized = true;
			onMaximize();
		}
		else if (wParam == SIZE_RESTORED) {
			if (isMaximized) {
				isMaximized = false;
				onRestore();
				onMouseMove(POINT{ INT_MAX, INT_MAX });
			}
		}
		w = static_cast<float>(GET_X_LPARAM(lParam));
		h = static_cast<float>(GET_Y_LPARAM(lParam));
		if (w <= 0 || h <= 0) return;
		layout();
		onSizeChanged();
	}

	void WinBase::posChange(POINT pos)
	{
		this->x = pos.x;
		this->y = pos.y;
		onMoved();
	}
	int WinBase::paint()
	{
		PAINTSTRUCT ps;
		BeginPaint(hwnd, &ps);
		EndPaint(hwnd, &ps);
		if (!isDirty) return 0;
		// 先清标志再 layout：layout 过程中子节点可能因内容重排而再次 refresh()
		// （例如宽度变化导致文本重新换行、高度变了要求二次布局）。若在 layout 之后
		// 才清，那次 refresh 置的 isDirty 会被这里抹掉，重排就丢了一帧。
		isDirty = false;
		layout();
		return 0;
	}
}
