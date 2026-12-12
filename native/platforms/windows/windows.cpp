#include "common.h"
#include "windows_strings.h"
#include "application_windows.h"
#include "selection_script.h"
#include "windows_dpi.h"
#include <windows.h>
#include <shellapi.h>
#include <dwmapi.h>
#include <wrl.h>
#include <WebView2.h>
#include <memory>
#include <utility>

using Microsoft::WRL::Callback;
using Microsoft::WRL::ComPtr;

namespace {
constexpr UINT sync_visibility_message = WM_APP + 0x41;

struct Browser {
    HWND window = nullptr;
    ComPtr<ICoreWebView2Controller> controller;
    ComPtr<ICoreWebView2> view;
    wb_callback callback = nullptr;
    void* context = nullptr;
    bool alive = true;
    bool ready = false;
    bool developer_tools = false;
    bool default_context_menu = true;
    bool open_external_links = false;
    bool has_navigation = false;
    bool html = false;
    std::wstring pending;
    std::shared_ptr<LocalApp> app;
    ComPtr<ICoreWebView2Environment> environment;
    bool embedded = false;
    bool custom_chrome = false;
    bool notify_close = false;
    int window_state = 0;
    bool visibility_sync_pending = false;
    bool theme_configured = false;
    bool dark_theme = false;
    bool follow_system_theme = false;
    unsigned int background_rgb = 0xFFFFFF;
    HICON small_icon = nullptr;
    HICON large_icon = nullptr;

    ~Browser() {
        if (small_icon) DestroyIcon(small_icon);
        if (large_icon) DestroyIcon(large_icon);
    }

    void emit(int kind, const std::string& text = {}) const {
        if (alive && callback) callback(context, kind, text.c_str());
    }

    HRESULT apply_webview_theme() const {
        if (!theme_configured || !controller || !view) return S_OK;
        ComPtr<ICoreWebView2Controller2> themed_controller;
        HRESULT hr = controller.As(&themed_controller);
        if (FAILED(hr)) return hr;
        COREWEBVIEW2_COLOR color{255, static_cast<BYTE>(background_rgb >> 16),
            static_cast<BYTE>(background_rgb >> 8), static_cast<BYTE>(background_rgb)};
        ComPtr<ICoreWebView2_13> profiled_view;
        hr = view.As(&profiled_view);
        if (FAILED(hr)) return hr;
        ComPtr<ICoreWebView2Profile> profile;
        hr = profiled_view->get_Profile(&profile);
        if (FAILED(hr)) return hr;
        hr = profile->put_PreferredColorScheme(follow_system_theme ? COREWEBVIEW2_PREFERRED_COLOR_SCHEME_AUTO :
            dark_theme ? COREWEBVIEW2_PREFERRED_COLOR_SCHEME_DARK : COREWEBVIEW2_PREFERRED_COLOR_SCHEME_LIGHT);
        if (FAILED(hr)) return hr;
        return themed_controller->put_DefaultBackgroundColor(color);
    }

    void resize() const {
        if (controller && window && !IsIconic(window)) {
            RECT bounds{};
            if (!GetClientRect(window, &bounds)) {
                emit(3, "Cannot read WebView2 client bounds.");
                return;
            }
            if (bounds.right <= bounds.left || bounds.bottom <= bounds.top) return;
            const HRESULT hr = controller->put_Bounds(bounds);
            if (FAILED(hr)) emit(3, hresult("Resize WebView2", hr));
        }
    }

    void position_changed() const {
        if (controller) {
            const HRESULT hr = controller->NotifyParentWindowPositionChanged();
            if (FAILED(hr)) emit(3, hresult("Notify WebView2 window position", hr));
        }
    }

    void visibility_changed(bool visible) const {
        if (!controller || !window) return;
        const HRESULT hr = controller->put_IsVisible(visible ? TRUE : FALSE);
        if (FAILED(hr)) { emit(3, hresult("Set WebView2 visibility", hr)); return; }
        if (visible) {
            resize();
            position_changed();
            if (!RedrawWindow(window, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN))
                emit(3, "Cannot invalidate restored WebView2 window.");
        }
    }

    void queue_visibility_sync() {
        if (!controller || !window || visibility_sync_pending) return;
        // Show/size notifications can precede the final HWND visibility and iconic state.
        visibility_sync_pending = true;
        if (!PostMessageW(window, sync_visibility_message, 0, 0)) {
            visibility_sync_pending = false;
            emit(3, "Cannot schedule WebView2 visibility synchronization.");
        }
    }

    HRESULT navigate() {
        return html ? view->NavigateToString(pending.c_str()) : view->Navigate(pending.c_str());
    }
};

using Owner = std::shared_ptr<Browser>;
Browser& browser(void* value) { return **static_cast<Owner*>(value); }

bool is_http_url(const std::wstring& uri) {
    return (uri.size() >= 7 && CompareStringOrdinal(uri.c_str(), 7, L"http://", -1, TRUE) == CSTR_EQUAL) ||
        (uri.size() >= 8 && CompareStringOrdinal(uri.c_str(), 8, L"https://", -1, TRUE) == CSTR_EQUAL);
}

void open_external_url(const Owner& state, const std::wstring& uri) {
    const auto result = reinterpret_cast<INT_PTR>(
        ShellExecuteW(nullptr, L"open", uri.c_str(), nullptr, nullptr, SW_SHOWNORMAL));
    if (result <= 32)
        state->emit(3, "Could not open link in the system browser (ShellExecute error "
            + std::to_string(result) + ").");
}

int cursor_centered_bounds(int width, int height, RECT& bounds) {
    POINT cursor{};
    if (!GetCursorPos(&cursor)) return fail("Cannot read cursor position for window centering.");
    MONITORINFO monitor{sizeof(MONITORINFO)};
    if (!GetMonitorInfoW(MonitorFromPoint(cursor, MONITOR_DEFAULTTONEAREST), &monitor))
        return fail("Cannot read cursor monitor work area.");
    const RECT& work = monitor.rcWork;
    width = std::min<LONG>(width, std::max(1L, (work.right - work.left) * 9 / 10));
    height = std::min<LONG>(height, std::max(1L, (work.bottom - work.top) * 9 / 10));
    bounds.left = work.left + (work.right - work.left - width) / 2;
    bounds.top = work.top + (work.bottom - work.top - height) / 2;
    bounds.right = bounds.left + width;
    bounds.bottom = bounds.top + height;
    return 1;
}

LRESULT CALLBACK window_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    auto* state = reinterpret_cast<Browser*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (message == WM_NCCREATE) {
        state = static_cast<Browser*>(reinterpret_cast<CREATESTRUCTW*>(lparam)->lpCreateParams);
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(state));
    }
    if (state) {
        if (message == WM_ERASEBKGND && state->theme_configured) {
            RECT bounds{};
            if (!GetClientRect(window, &bounds)) {
                state->emit(3, "Cannot read window theme bounds.");
                return 0;
            }
            const auto color = state->background_rgb;
            if (SetDCBrushColor(reinterpret_cast<HDC>(wparam),
                RGB((color >> 16) & 255, (color >> 8) & 255, color & 255)) == CLR_INVALID) {
                state->emit(3, "Cannot set window theme brush color.");
                return 0;
            }
            if (!FillRect(reinterpret_cast<HDC>(wparam), &bounds, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)))) {
                state->emit(3, "Cannot paint window theme background.");
                return 0;
            }
            return 1;
        }
        if (message == sync_visibility_message) {
            state->visibility_sync_pending = false;
            state->visibility_changed(IsWindowVisible(window) && !IsIconic(window));
            return 0;
        }
        if (message == WM_CLOSE && state->notify_close) {
            state->emit(9);
            return 0;
        }
        if (message == WM_NCCALCSIZE && wparam && state->custom_chrome) {
            if (IsZoomed(window)) {
                auto* parameters = reinterpret_cast<NCCALCSIZE_PARAMS*>(lparam);
                MONITORINFO monitor{sizeof(MONITORINFO)};
                // During restore the HWND can still have its minimized placement.
                if (!GetMonitorInfoW(MonitorFromRect(&parameters->rgrc[0], MONITOR_DEFAULTTONEAREST), &monitor)) {
                    state->emit(3, "Cannot read maximized monitor work area.");
                    return DefWindowProcW(window, message, wparam, lparam);
                }
                parameters->rgrc[0] = monitor.rcWork;
            }
            return 0;
        }
        if (message == WM_DPICHANGED && !state->embedded) {
            const RECT& bounds = *reinterpret_cast<RECT*>(lparam);
            if (!SetWindowPos(window, nullptr, bounds.left, bounds.top,
                bounds.right - bounds.left, bounds.bottom - bounds.top, SWP_NOZORDER | SWP_NOACTIVATE))
                state->emit(3, "Cannot apply DPI-adjusted window bounds.");
            state->position_changed();
            return 0;
        }
        if (message == WM_MOVE) state->position_changed();
        if (message == WM_SHOWWINDOW) {
            if (!wparam) state->visibility_changed(false);
            else state->queue_visibility_sync();
        }
        if (message == WM_WINDOWPOSCHANGED ||
            (message == WM_ACTIVATE && LOWORD(wparam) != WA_INACTIVE) ||
            message == WM_DISPLAYCHANGE ||
            (message == WM_POWERBROADCAST &&
                (wparam == PBT_APMRESUMEAUTOMATIC || wparam == PBT_APMRESUMESUSPEND)))
            state->queue_visibility_sync();
        if (message == WM_SIZE) {
            if (wparam == SIZE_MINIMIZED) state->visibility_changed(false);
            else state->queue_visibility_sync();
            const int next = wparam == SIZE_MINIMIZED ? 1 : wparam == SIZE_MAXIMIZED ? 2 : 0;
            if (!state->embedded && next != state->window_state) {
                state->window_state = next;
                state->emit(10);
            }
        }
        if (message == WM_SETFOCUS && state->controller)
            state->controller->MoveFocus(COREWEBVIEW2_MOVE_FOCUS_REASON_PROGRAMMATIC);
        if (message == WM_DESTROY) {
            state->window = nullptr;
            state->ready = false;
            if (state->controller) state->controller->Close();
            state->view.Reset();
            state->controller.Reset();
        }
        if (message == WM_NCDESTROY) {
            state->window = nullptr;
            SetWindowLongPtrW(window, GWLP_USERDATA, 0);
            state->emit(4);
        }
    }
    return DefWindowProcW(window, message, wparam, lparam);
}

void initialize_controller(const Owner& state, ICoreWebView2Controller* controller) {
    state->controller = controller;
    HRESULT hr = controller->get_CoreWebView2(&state->view);
    if (FAILED(hr)) { state->emit(11, hresult("get_CoreWebView2", hr)); return; }
    hr = state->apply_webview_theme();
    if (FAILED(hr)) { state->emit(11, hresult("Configure WebView2 theme", hr)); return; }
    state->visibility_changed(IsWindowVisible(state->window) && !IsIconic(state->window));
    ComPtr<ICoreWebView2Settings> settings;
    hr = state->view->get_Settings(&settings);
    if (FAILED(hr)) { state->emit(11, hresult("get_Settings", hr)); return; }
    hr = settings->put_AreDevToolsEnabled(state->developer_tools);
    if (FAILED(hr)) { state->emit(11, hresult("Configure developer tools", hr)); return; }
    hr = settings->put_AreDefaultContextMenusEnabled(state->default_context_menu);
    if (FAILED(hr)) { state->emit(11, hresult("Configure default context menu", hr)); return; }

    std::weak_ptr<Browser> weak = state;
    EventRegistrationToken token{};
    if (!state->app) {
        hr = state->view->add_NavigationStarting(
            Callback<ICoreWebView2NavigationStartingEventHandler>(
                [weak](ICoreWebView2*, ICoreWebView2NavigationStartingEventArgs* args) -> HRESULT {
                    if (auto state = weak.lock(); state && state->alive && state->open_external_links) {
                        BOOL user_initiated = FALSE;
                        LPWSTR uri = nullptr;
                        if (SUCCEEDED(args->get_IsUserInitiated(&user_initiated)) && user_initiated &&
                            SUCCEEDED(args->get_Uri(&uri)) && uri) {
                            const std::wstring destination(uri);
                            if (is_http_url(destination)) {
                                const HRESULT canceled = args->put_Cancel(TRUE);
                                if (FAILED(canceled))
                                    state->emit(3, hresult("Cancel in-WebView navigation", canceled));
                                else
                                    open_external_url(state, destination);
                            }
                        }
                        CoTaskMemFree(uri);
                    }
                    return S_OK;
                }).Get(), &token);
        if (FAILED(hr)) { state->emit(11, hresult("Register external link handler", hr)); return; }
        hr = state->view->add_NewWindowRequested(
            Callback<ICoreWebView2NewWindowRequestedEventHandler>(
                [weak](ICoreWebView2*, ICoreWebView2NewWindowRequestedEventArgs* args) -> HRESULT {
                    if (auto state = weak.lock(); state && state->alive && state->open_external_links) {
                        BOOL user_initiated = FALSE;
                        LPWSTR uri = nullptr;
                        if (SUCCEEDED(args->get_IsUserInitiated(&user_initiated)) && user_initiated &&
                            SUCCEEDED(args->get_Uri(&uri)) && uri) {
                            const std::wstring destination(uri);
                            if (is_http_url(destination)) {
                                const HRESULT handled = args->put_Handled(TRUE);
                                if (FAILED(handled))
                                    state->emit(3, hresult("Handle external popup", handled));
                                else
                                    open_external_url(state, destination);
                            }
                        }
                        CoTaskMemFree(uri);
                    }
                    return S_OK;
                }).Get(), &token);
        if (FAILED(hr)) { state->emit(11, hresult("Register external popup handler", hr)); return; }
    }
    if (state->app) {
        state->app->environment = state->environment;
        state->app->emit = [weak](int kind, const std::string& text) {
            if (auto owner = weak.lock()) owner->emit(kind, text);
        };
        hr = state->app->install(state->view.Get());
        if (FAILED(hr)) { state->emit(11, hresult("Install local application policy", hr)); return; }
        hr = settings->put_AreHostObjectsAllowed(FALSE);
        if (FAILED(hr)) { state->emit(11, hresult("Disable host objects", hr)); return; }
        hr = settings->put_AreDefaultScriptDialogsEnabled(FALSE);
        if (FAILED(hr)) { state->emit(11, hresult("Disable script dialogs", hr)); return; }
    }
    hr = state->view->add_WebMessageReceived(
        Callback<ICoreWebView2WebMessageReceivedEventHandler>(
            [weak](ICoreWebView2*, ICoreWebView2WebMessageReceivedEventArgs* args) -> HRESULT {
                if (auto state = weak.lock(); state && state->alive) {
                    LPWSTR message = nullptr;
                    const HRESULT result = args->TryGetWebMessageAsString(&message);
                    if (SUCCEEDED(result)) {
                        if (!state->app || !state->app->receive(args, message ? message : L""))
                            state->emit(2, utf8(message));
                    }
                    else state->emit(3, "JavaScript messages must be strings.");
                    CoTaskMemFree(message);
                }
                return S_OK;
            }).Get(), &token);
    if (FAILED(hr)) { state->emit(11, hresult("Register message handler", hr)); return; }

    hr = state->view->add_NavigationCompleted(
        Callback<ICoreWebView2NavigationCompletedEventHandler>(
            [weak](ICoreWebView2* view, ICoreWebView2NavigationCompletedEventArgs* args) -> HRESULT {
                if (auto state = weak.lock(); state && state->alive) {
                    BOOL success = FALSE;
                    args->get_IsSuccess(&success);
                    if (success) {
                        LPWSTR source = nullptr;
                        const HRESULT result = view->get_Source(&source);
                        if (SUCCEEDED(result)) state->emit(1, utf8(source));
                        else state->emit(3, hresult("Get navigation URL", result));
                        CoTaskMemFree(source);
                    } else {
                        COREWEBVIEW2_WEB_ERROR_STATUS status{};
                        args->get_WebErrorStatus(&status);
                        state->emit(3, "Navigation failed (WebView2 status " + std::to_string(status) + ").");
                    }
                }
                return S_OK;
            }).Get(), &token);
    if (FAILED(hr)) { state->emit(11, hresult("Register navigation handler", hr)); return; }

    hr = state->view->add_ProcessFailed(Callback<ICoreWebView2ProcessFailedEventHandler>(
        [weak](ICoreWebView2*, ICoreWebView2ProcessFailedEventArgs* args) -> HRESULT {
            if (auto state = weak.lock(); state && state->alive) {
                if (state->app) state->app->invalidate();
                COREWEBVIEW2_PROCESS_FAILED_KIND kind{};
                args->get_ProcessFailedKind(&kind);
                state->emit(8, "WebView2 process failed (kind " + std::to_string(kind) + ").");
            }
            return S_OK;
        }).Get(), &token);
    if (FAILED(hr)) { state->emit(11, hresult("Register process handler", hr)); return; }

    std::wstring bridge =
        L"window.external = window.external || {};"
        L"window.external.sendMessage = message => window.chrome.webview.postMessage(JSON.stringify(String(message)));";
    bridge += wide(selection_script);
    if (state->app) bridge += state->app->script;
    hr = state->view->AddScriptToExecuteOnDocumentCreated(
        bridge.c_str(),
        Callback<ICoreWebView2AddScriptToExecuteOnDocumentCreatedCompletedHandler>(
            [weak](HRESULT result, LPCWSTR) -> HRESULT {
                if (auto state = weak.lock(); state && state->alive && state->window) {
                    if (FAILED(result)) state->emit(11, hresult("Install messaging bridge", result));
                    else {
                        state->ready = true;
                        if (state->has_navigation) {
                            const HRESULT navigation = state->navigate();
                            if (FAILED(navigation)) state->emit(3, hresult("Navigate", navigation));
                        }
                    }
                }
                return S_OK;
            }).Get());
    if (FAILED(hr)) state->emit(11, hresult("Install messaging bridge", hr));
}
}

static void* create_browser(void* parent, const char* title, int width, int height,
    int developer_tools, int default_context_menu, const char* user_data,
    wb_callback callback, void* context, bool center_on_cursor) {
    // Scope the thread context: independent windows stay PMv2 without changing their host's defaults.
    DpiScope dpi(static_cast<HWND>(parent));
    if (!dpi.previous) {
        fail("Cannot configure window DPI awareness (Win32 " + std::to_string(GetLastError()) + ").");
        return nullptr;
    }
    int x = CW_USEDEFAULT;
    int y = CW_USEDEFAULT;
    if (center_on_cursor) {
        if (parent) { fail("Startup centering requires a standalone window."); return nullptr; }
        RECT bounds{};
        if (!cursor_centered_bounds(width, height, bounds)) return nullptr;
        x = bounds.left;
        y = bounds.top;
        width = bounds.right - bounds.left;
        height = bounds.bottom - bounds.top;
    }
    const HRESULT ole = OleInitialize(nullptr);
    if (FAILED(ole)) { fail(hresult("OleInitialize (STA required)", ole)); return nullptr; }
    static const ATOM window_class = [] {
        WNDCLASSW type{};
        type.hInstance = GetModuleHandleW(nullptr);
        type.lpfnWndProc = window_proc;
        type.lpszClassName = L"WPFDevelopersWebBrowserHost";
        type.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        return RegisterClassW(&type);
    }();
    if (!window_class) {
        fail("Could not register the browser window class.");
        OleUninitialize();
        return nullptr;
    }
    auto state = std::make_shared<Browser>();
    state->callback = callback;
    state->context = context;
    state->developer_tools = developer_tools != 0;
    state->default_context_menu = default_context_menu != 0;
    state->embedded = parent != nullptr;
    const DWORD style = parent ? WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS : WS_OVERLAPPEDWINDOW;
    state->window = CreateWindowExW(0, MAKEINTATOM(window_class), wide(title).c_str(), style,
        x, y, width, height, static_cast<HWND>(parent), nullptr,
        GetModuleHandleW(nullptr), state.get());
    if (!state->window) {
        fail("Could not create the browser HWND.");
        OleUninitialize();
        return nullptr;
    }
    const HRESULT hr = CreateCoreWebView2EnvironmentWithOptions(nullptr, wide(user_data).c_str(), nullptr,
        Callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>(
            [state](HRESULT result, ICoreWebView2Environment* environment) -> HRESULT {
                if (!state->alive || !state->window) return S_OK;
                if (FAILED(result) || !environment) {
                    state->emit(11, hresult("Create WebView2 environment; install the WebView2 Runtime", result));
                    return S_OK;
                }
                state->environment = environment;
                const HRESULT hr = environment->CreateCoreWebView2Controller(state->window,
                    Callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>(
                        [state](HRESULT result, ICoreWebView2Controller* controller) -> HRESULT {
                            if (!state->alive || !state->window) {
                                if (controller) controller->Close();
                                return S_OK;
                            }
                            if (FAILED(result) || !controller)
                                state->emit(11, hresult("Create WebView2 controller", result));
                            else initialize_controller(state, controller);
                            return S_OK;
                        }).Get());
                if (FAILED(hr)) state->emit(11, hresult("Create WebView2 controller", hr));
                return S_OK;
            }).Get());
    if (FAILED(hr)) {
        state->alive = false;
        DestroyWindow(state->window);
        fail(hresult("Create WebView2 environment; install the WebView2 Runtime", hr));
        OleUninitialize();
        return nullptr;
    }
    ShowWindow(state->window, SW_SHOW);
    return new Owner(std::move(state));
}

WB_EXPORT void* WB_CALL wb_create(void* parent, const char* title, int width, int height,
    int developer_tools, int default_context_menu, const char* user_data,
    wb_callback callback, void* context) {
    return create_browser(parent, title, width, height, developer_tools, default_context_menu,
        user_data, callback, context, false);
}

WB_EXPORT void* WB_CALL wb_create_centered(void* parent, const char* title, int width, int height,
    int developer_tools, int default_context_menu, const char* user_data,
    wb_callback callback, void* context) {
    return create_browser(parent, title, width, height, developer_tools, default_context_menu,
        user_data, callback, context, true);
}

WB_EXPORT void* WB_CALL wb_handle(void* value) { return browser(value).window; }
WB_EXPORT int WB_CALL wb_is_open(void* value) { return browser(value).window != nullptr; }

WB_EXPORT int WB_CALL wb_navigate(void* value, const char* content, int is_html) {
    auto& state = browser(value);
    if (!state.window) return fail("The browser is closed.");
    if (state.app && (is_html || !state.app->contains(wide(content))))
        return fail("Local application navigation must remain within its resource origin.");
    state.pending = wide(content);
    state.html = is_html != 0;
    state.has_navigation = true;
    if (!state.ready) return 1;
    const HRESULT hr = state.navigate();
    return SUCCEEDED(hr) ? 1 : fail(hresult("Navigate", hr));
}

WB_EXPORT int WB_CALL wb_set_open_external_links(void* value, int enabled) {
    auto& state = browser(value);
    if (!state.window) return fail("The browser is closed.");
    if (enabled != 0 && enabled != 1) return fail("Invalid external link option.");
    state.open_external_links = enabled != 0;
    return 1;
}

WB_EXPORT int WB_CALL wb_features() { return 15; }

WB_EXPORT int WB_CALL wb_window_set_theme(void* value, int dark, unsigned int background_rgb, int follow_system) {
    auto& state = browser(value);
    if (!state.window || state.embedded) return fail("Window themes require an open standalone window.");
    if ((dark != 0 && dark != 1) || (follow_system != 0 && follow_system != 1) || background_rgb > 0xFFFFFF)
        return fail("Invalid window theme.");
    BOOL enabled = dark ? TRUE : FALSE;
    HRESULT hr = DwmSetWindowAttribute(state.window, 20, &enabled, sizeof(enabled));
    if (FAILED(hr) && hr != E_INVALIDARG) return fail(hresult("Configure dark window frame", hr));
    state.theme_configured = true;
    state.dark_theme = dark != 0;
    state.follow_system_theme = follow_system != 0;
    state.background_rgb = background_rgb;
    hr = state.apply_webview_theme();
    if (FAILED(hr)) return fail(hresult("Configure WebView2 theme", hr));
    if (!RedrawWindow(state.window, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN))
        return fail("Cannot redraw themed browser window.");
    return 1;
}

WB_EXPORT int WB_CALL wb_window_set_chrome(void* value, int custom) {
    auto& state = browser(value);
    if (!state.window || state.embedded) return fail("Custom chrome requires an open standalone window.");
    if (custom != 0 && custom != 1) return fail("Invalid custom chrome flag.");
    MARGINS margins{custom, custom, custom, custom};
    HRESULT hr = DwmExtendFrameIntoClientArea(state.window, &margins);
    if (FAILED(hr)) return fail(hresult("Configure window shadow", hr));
    DWORD corners = custom ? 2 : 0;
    hr = DwmSetWindowAttribute(state.window, 33, &corners, sizeof(corners));
    // Windows 10 does not support the Windows 11 corner/border attributes.
    if (FAILED(hr) && hr != E_INVALIDARG) return fail(hresult("Configure window corners", hr));
    DWORD border = 0xFFFFFFFF;
    hr = DwmSetWindowAttribute(state.window, 34, &border, sizeof(border));
    if (FAILED(hr) && hr != E_INVALIDARG) return fail(hresult("Configure window border", hr));
    state.custom_chrome = custom != 0;
    if (!SetWindowPos(state.window, nullptr, 0, 0, 0, 0,
        SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED))
        return fail("Cannot recalculate the window frame.");
    return 1;
}

WB_EXPORT int WB_CALL wb_window_state(void* value) {
    auto& state = browser(value);
    if (!state.window || state.embedded) {
        fail("Window state requires an open standalone window.");
        return -1;
    }
    return IsIconic(state.window) ? 1 : IsZoomed(state.window) ? 2 : 0;
}

WB_EXPORT int WB_CALL wb_window_set_icon(void* value, const char* path) {
    auto& state = browser(value);
    if (!state.window || state.embedded) return fail("Window icons require an open standalone window.");
    const UINT dpi = GetDpiForWindow(state.window);
    const auto filename = wide(path);
    HICON small_handle = static_cast<HICON>(LoadImageW(nullptr, filename.c_str(), IMAGE_ICON,
        GetSystemMetricsForDpi(SM_CXSMICON, dpi), GetSystemMetricsForDpi(SM_CYSMICON, dpi), LR_LOADFROMFILE));
    if (!small_handle) return fail("Cannot load small window icon (Win32 " + std::to_string(GetLastError()) + ").");
    HICON large = static_cast<HICON>(LoadImageW(nullptr, filename.c_str(), IMAGE_ICON,
        GetSystemMetricsForDpi(SM_CXICON, dpi), GetSystemMetricsForDpi(SM_CYICON, dpi), LR_LOADFROMFILE));
    if (!large) {
        const DWORD error = GetLastError();
        DestroyIcon(small_handle);
        return fail("Cannot load large window icon (Win32 " + std::to_string(error) + ").");
    }
    SendMessageW(state.window, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(small_handle));
    SendMessageW(state.window, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(large));
    if (state.small_icon) DestroyIcon(state.small_icon);
    if (state.large_icon) DestroyIcon(state.large_icon);
    state.small_icon = small_handle;
    state.large_icon = large;
    return 1;
}

WB_EXPORT int WB_CALL wb_window_action(void* value, int action, int argument) {
    auto& state = browser(value);
    HWND window = state.window;
    if (!window || state.embedded) return fail("Window operations require an open standalone window.");
    DpiScope dpi(window);
    if (!dpi.previous) return fail("Cannot configure DPI context for window operation.");
    switch (action) {
    case 1:
        ShowWindow(window, IsIconic(window) ? SW_RESTORE : SW_SHOW);
        state.queue_visibility_sync();
        return 1;
    case 2: ShowWindow(window, SW_HIDE); return 1;
    case 3:
        state.queue_visibility_sync();
        return SetForegroundWindow(window) ? 1 : fail("Windows denied foreground window activation.");
    case 4: ShowWindow(window, SW_MINIMIZE); return 1;
    case 5: ShowWindow(window, SW_MAXIMIZE); return 1;
    case 6:
        ShowWindow(window, SW_RESTORE);
        state.queue_visibility_sync();
        return 1;
    case 7:
    case 8: {
        if (action == 8 && (argument < HTLEFT || argument > HTBOTTOMRIGHT))
            return fail("Invalid window resize edge.");
        if (IsZoomed(window) && action == 8) return 1;
        POINT point{};
        if (!GetCursorPos(&point)) return fail("Cannot read cursor position.");
        ReleaseCapture();
        SendMessageW(window, WM_NCLBUTTONDOWN, action == 7 ? HTCAPTION : argument,
            MAKELPARAM(point.x, point.y));
        return 1;
    }
    case 9: {
        HMENU menu = GetSystemMenu(window, FALSE);
        if (!menu) return fail("The window has no system menu.");
        const bool maximized = IsZoomed(window) != FALSE;
        for (UINT command : {SC_SIZE, SC_MOVE, SC_MINIMIZE, SC_MAXIMIZE, SC_RESTORE}) {
            const bool enabled = command == SC_RESTORE ? maximized : command == SC_MINIMIZE || !maximized;
            if (EnableMenuItem(menu, command, enabled ? MF_ENABLED : MF_GRAYED) == static_cast<UINT>(-1))
                return fail("Cannot update the system menu.");
        }
        POINT point{};
        if (!GetCursorPos(&point)) return fail("Cannot read cursor position.");
        SetLastError(ERROR_SUCCESS);
        const UINT selected = TrackPopupMenuEx(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON,
            point.x, point.y, window, nullptr);
        if (!selected && GetLastError() != ERROR_SUCCESS) return fail("Cannot display the system menu.");
        if (selected) SendMessageW(window, WM_SYSCOMMAND, selected, 0);
        return 1;
    }
    case 10:
        if (argument != 0 && argument != 1) return fail("Invalid close notification flag.");
        state.notify_close = argument != 0;
        return 1;
    case 11: {
        if (IsIconic(window) || IsZoomed(window))
            return fail("Centering requires a normal window; restore it first.");
        RECT bounds{};
        if (!GetWindowRect(window, &bounds)) return fail("Cannot read window bounds for centering.");
        if (!cursor_centered_bounds(bounds.right - bounds.left, bounds.bottom - bounds.top, bounds))
            return 0;
        const int width = bounds.right - bounds.left;
        const int height = bounds.bottom - bounds.top;
        const int x = bounds.left;
        const int y = bounds.top;
        const UINT previous_dpi = GetDpiForWindow(window);
        if (!SetWindowPos(window, nullptr, x, y, width, height, SWP_NOZORDER | SWP_NOACTIVATE))
            return fail("Cannot center window on cursor monitor.");
        // A cross-monitor move synchronously applies WM_DPICHANGED's suggested bounds.
        // Reapply the explicit physical bounds after that transition, not its scaled rectangle.
        if (GetDpiForWindow(window) != previous_dpi &&
            !SetWindowPos(window, nullptr, x, y, width, height, SWP_NOZORDER | SWP_NOACTIVATE))
            return fail("Cannot finalize window centering after DPI transition.");
        return 1;
    }
    default: return fail("Unknown window operation.");
    }
}

WB_EXPORT int WB_CALL wb_app_configure(void* value, const char* origin, const char* script) {
    auto& state = browser(value);
    if (!state.window || state.controller || state.view || state.ready || state.has_navigation || state.app)
        return fail("Configure the local application once, before navigation or event pumping.");
    const auto address = wide(origin);
    if (address.size() != 54 || address.compare(0, 11, L"https://wd-") != 0 ||
        address.substr(address.size() - 11) != L".localhost/")
        return fail("Invalid local application origin.");
    state.app = std::make_shared<LocalApp>();
    state.app->origin = address;
    state.app->script = wide(script);
    return 1;
}

WB_EXPORT int WB_CALL wb_app_resource(void* value, const char* path, const char* content_type,
    const unsigned char* bytes, int length) {
    auto& state = browser(value);
    if (!state.app || state.ready || state.has_navigation || length < 0 || length > 8 * 1024 * 1024)
        return fail("Resources must be registered before application navigation.");
    AppResource resource{wide(content_type), {}};
    if (length) resource.bytes.assign(bytes, bytes + length);
    if (!state.app->resources.emplace(wide(path), std::move(resource)).second)
        return fail("Duplicate application resource path.");
    return 1;
}

WB_EXPORT int WB_CALL wb_app_reply(void* value, unsigned long long epoch, const char* json) {
    auto& state = browser(value);
    if (!state.app || !state.window || !state.view)
        return fail("The local application is not open.");
    if (!state.app->authorized || state.app->epoch != epoch) return 2;
    const HRESULT hr = state.view->PostWebMessageAsJson(wide(json).c_str());
    return SUCCEEDED(hr) ? 1 : fail(hresult("Reply to application request", hr));
}

WB_EXPORT int WB_CALL wb_execute(void* value, const char* script) {
    auto& owner = *static_cast<Owner*>(value);
    if (!owner->ready || !owner->window) return fail("The WebView is not ready. Wait for NavigationCompleted.");
    std::weak_ptr<Browser> weak = owner;
    const HRESULT hr = owner->view->ExecuteScript(wide(script).c_str(),
        Callback<ICoreWebView2ExecuteScriptCompletedHandler>(
            [weak](HRESULT result, LPCWSTR) -> HRESULT {
                if (auto state = weak.lock(); state && FAILED(result))
                    state->emit(3, hresult("Execute JavaScript", result));
                return S_OK;
            }).Get());
    return SUCCEEDED(hr) ? 1 : fail(hresult("Execute JavaScript", hr));
}

WB_EXPORT int WB_CALL wb_poll(void*, int wait) {
    if (wait) MsgWaitForMultipleObjectsEx(0, nullptr, 16, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
    MSG message{};
    for (int i = 0; i < 128 && PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE); ++i) {
        if (message.message == WM_QUIT) {
            PostQuitMessage(static_cast<int>(message.wParam));
            return fail("The host application message loop has quit.");
        }
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    return 1;
}

WB_EXPORT void WB_CALL wb_close(void* value) {
    if (browser(value).window) DestroyWindow(browser(value).window);
}

WB_EXPORT void WB_CALL wb_destroy(void* value) {
    auto& state = browser(value);
    state.alive = false;
    wb_close(value);
    delete static_cast<Owner*>(value);
    OleUninitialize();
}
