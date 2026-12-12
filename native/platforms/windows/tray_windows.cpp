#include "tray_menu.h"
#include "windows_strings.h"
#include "windows_dpi.h"
#include <shellapi.h>
#include <dwmapi.h>
#include <gdiplus.h>
#include <memory>
#include <unordered_map>

namespace {
constexpr UINT tray_message = WM_APP + 71;
constexpr UINT arrow_message = WM_APP + 72;
constexpr UINT_PTR click_timer = 71;

struct Menu {
    HMENU handle = CreatePopupMenu();
    HBRUSH background = nullptr;
    struct Label { std::wstring text; bool submenu; };
    std::unordered_map<int, std::unique_ptr<Label>> labels;
    ~Menu() {
        if (handle) DestroyMenu(handle);
        if (background) DeleteObject(background);
    }
};

struct Tray : std::enable_shared_from_this<Tray> {
    HWND window = nullptr;
    NOTIFYICONDATAW data{};
    std::shared_ptr<Menu> menu;
    HICON icon = nullptr;
    wb_callback callback = nullptr;
    void* context = nullptr;
    std::unordered_set<int> commands;
    bool alive = true;
    bool tracking = false;
    bool themed = false;
    bool dark = false;
    bool double_click = false;
    bool pending_click = false;
    bool suppress_select = false;
    HWND rounded_popup = nullptr;

    void emit(int id, const char* text = "") const { if (alive) callback(context, id, text); }
};

using TrayOwner = std::shared_ptr<Tray>;
Tray& tray_state(void* value) { return **static_cast<TrayOwner*>(value); }

int shell_error(const char* operation) {
    return fail(std::string(operation) + " failed (Win32 " + std::to_string(GetLastError()) + ").");
}

int scale(HWND window, int value) { return MulDiv(value, GetDpiForWindow(window), 96); }

COLORREF menu_text_color(bool dark, bool selected, bool disabled) {
    return disabled ? RGB(146, 144, 138) :
        !dark && selected ? RGB(255, 255, 255) :
        dark ? RGB(238, 236, 230) : RGB(44, 43, 40);
}

Gdiplus::Status draw_highlight(HDC dc, const RECT& rect, int diameter, bool dark) {
    ULONG_PTR token = 0;
    Gdiplus::GdiplusStartupInput input;
    auto status = Gdiplus::GdiplusStartup(&token, &input, nullptr);
    if (status != Gdiplus::Ok) return status;
    {
        Gdiplus::Graphics graphics(dc);
        status = graphics.GetLastStatus();
        Gdiplus::GraphicsPath path;
        if (status == Gdiplus::Ok) status = path.GetLastStatus();
        Gdiplus::SolidBrush brush(dark ? Gdiplus::Color(255, 48, 49, 44) :
            Gdiplus::Color(255, 110, 110, 110));
        if (status == Gdiplus::Ok) status = brush.GetLastStatus();
        if (status == Gdiplus::Ok) status = graphics.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        if (status == Gdiplus::Ok) status = graphics.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHalf);
        if (status == Gdiplus::Ok) status = path.AddArc(rect.left, rect.top, diameter, diameter, 180, 90);
        if (status == Gdiplus::Ok) status = path.AddArc(rect.right - diameter, rect.top, diameter, diameter, 270, 90);
        if (status == Gdiplus::Ok) status = path.AddArc(rect.right - diameter, rect.bottom - diameter, diameter, diameter, 0, 90);
        if (status == Gdiplus::Ok) status = path.AddArc(rect.left, rect.bottom - diameter, diameter, diameter, 90, 90);
        if (status == Gdiplus::Ok) status = path.CloseFigure();
        if (status == Gdiplus::Ok) status = graphics.FillPath(&brush, &path);
    }
    Gdiplus::GdiplusShutdown(token);
    return status;
}

Gdiplus::Status draw_menu_glyph(HDC dc, COLORREF color, float x, float y, UINT dpi, bool arrow) {
    ULONG_PTR token = 0;
    Gdiplus::GdiplusStartupInput input;
    auto status = Gdiplus::GdiplusStartup(&token, &input, nullptr);
    if (status != Gdiplus::Ok) return status;
    {
        const float factor = dpi / 96.0f;
        Gdiplus::Graphics graphics(dc);
        status = graphics.GetLastStatus();
        Gdiplus::Pen pen(Gdiplus::Color(255, GetRValue(color), GetGValue(color), GetBValue(color)),
            1.25f * factor);
        if (status == Gdiplus::Ok) status = pen.GetLastStatus();
        if (status == Gdiplus::Ok) status = graphics.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        if (status == Gdiplus::Ok) status = pen.SetLineJoin(Gdiplus::LineJoinRound);
        if (status == Gdiplus::Ok) status = pen.SetStartCap(Gdiplus::LineCapRound);
        if (status == Gdiplus::Ok) status = pen.SetEndCap(Gdiplus::LineCapRound);
        Gdiplus::PointF points[3];
        if (arrow) {
            points[0] = {x - 2 * factor, y - 3.5f * factor};
            points[1] = {x + 1.5f * factor, y};
            points[2] = {x - 2 * factor, y + 3.5f * factor};
        } else {
            points[0] = {x - 4 * factor, y};
            points[1] = {x - factor, y + 2.5f * factor};
            points[2] = {x + 4 * factor, y - 3 * factor};
        }
        if (status == Gdiplus::Ok) status = graphics.DrawLines(&pen, points, 3);
    }
    Gdiplus::GdiplusShutdown(token);
    return status;
}

bool theme_menu(HMENU menu, HBRUSH background) {
    MENUINFO appearance{sizeof(appearance)};
    appearance.fMask = MIM_BACKGROUND;
    appearance.hbrBack = background;
    if (!SetMenuInfo(menu, &appearance)) return false;
    for (int i = 0; i < GetMenuItemCount(menu); ++i) {
        MENUITEMINFOW item{sizeof(item)};
        item.fMask = MIIM_FTYPE | MIIM_SUBMENU;
        if (!GetMenuItemInfoW(menu, i, TRUE, &item)) return false;
        item.fMask = MIIM_FTYPE | MIIM_BITMAP;
        item.hbmpItem = nullptr;
        if (!(item.fType & MFT_SEPARATOR)) item.fType |= MFT_OWNERDRAW;
        if (!SetMenuItemInfoW(menu, i, TRUE, &item)) return false;
        if (item.hSubMenu && !theme_menu(item.hSubMenu, background)) return false;
    }
    return true;
}

bool apply_theme(Tray& tray, Menu& menu) {
    HBRUSH background = CreateSolidBrush(tray.dark ? RGB(38, 39, 36) : RGB(255, 255, 255));
    if (!background) return false;
    if (!theme_menu(menu.handle, background)) { DeleteObject(background); return false; }
    if (menu.background) DeleteObject(menu.background);
    menu.background = background;
    return true;
}

void draw_menu_item(Tray& tray, const DRAWITEMSTRUCT& item) {
    const auto* label = reinterpret_cast<const Menu::Label*>(item.itemData);
    if (!label) return;
    bool selected = (item.itemState & ODS_SELECTED) != 0;
    bool disabled = (item.itemState & ODS_DISABLED) != 0;
    HBRUSH background = CreateSolidBrush(tray.dark ? RGB(38, 39, 36) : RGB(255, 255, 255));
    FillRect(item.hDC, &item.rcItem, background);
    DeleteObject(background);
    if (selected) {
        RECT highlight = item.rcItem;
        InflateRect(&highlight, -scale(tray.window, 4), -scale(tray.window, 2));
        auto status = draw_highlight(item.hDC, highlight, scale(tray.window, 8), tray.dark);
        if (status != Gdiplus::Ok) {
            std::string error = "Draw tray menu highlight failed (GDI+ " +
                std::to_string(static_cast<int>(status)) + ").";
            tray.emit(0, error.c_str());
            return;
        }
    }
    NONCLIENTMETRICSW metrics{sizeof(metrics)};
    if (!SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof(metrics), &metrics, 0,
            GetDpiForWindow(tray.window))) {
        shell_error("Read tray menu font");
        tray.emit(0, wb_error.c_str());
        return;
    }
    HFONT font = CreateFontIndirectW(&metrics.lfMenuFont);
    if (!font) { shell_error("Create tray menu font"); tray.emit(0, wb_error.c_str()); return; }
    int saved = SaveDC(item.hDC);
    SelectObject(item.hDC, font);
    SetBkMode(item.hDC, TRANSPARENT);
    SetTextColor(item.hDC, menu_text_color(tray.dark, selected, disabled));
    RECT text = item.rcItem;
    text.left += scale(tray.window, 30);
    text.right -= scale(tray.window, 24);
    UINT flags = DT_SINGLELINE | DT_VCENTER | DT_LEFT;
    if (item.itemState & ODS_NOACCEL) flags |= DT_HIDEPREFIX;
    DrawTextW(item.hDC, label->text.c_str(), static_cast<int>(label->text.size()), &text, flags);
    RestoreDC(item.hDC, saved);
    DeleteObject(font);
    if (item.itemState & ODS_CHECKED) {
        auto status = draw_menu_glyph(item.hDC, menu_text_color(tray.dark, selected, disabled),
            static_cast<float>(item.rcItem.left + scale(tray.window, 18)),
            (item.rcItem.top + item.rcItem.bottom) / 2.0f, GetDpiForWindow(tray.window), false);
        if (status != Gdiplus::Ok) {
            std::string error = "Draw tray menu check failed (GDI+ " +
                std::to_string(static_cast<int>(status)) + ").";
            tray.emit(0, error.c_str());
            return;
        }
    }
    if (label->submenu && tray.tracking) {
        // User32 draws its arrow after WM_DRAWITEM returns.
        if (!PostMessageW(tray.window, arrow_message, 0, item.itemID)) {
            shell_error("Schedule tray submenu arrow");
            tray.emit(0, wb_error.c_str());
        }
    }
}

enum class MenuItemSearch { found, missing, failed };

MenuItemSearch find_menu_item(HMENU menu, UINT id, HMENU& parent, UINT& position, MENUITEMINFOW& result) {
    int count = GetMenuItemCount(menu);
    if (count < 0) return MenuItemSearch::failed;
    for (int i = 0; i < count; ++i) {
        MENUITEMINFOW item{sizeof(item)};
        item.fMask = MIIM_ID | MIIM_STATE | MIIM_SUBMENU;
        if (!GetMenuItemInfoW(menu, i, TRUE, &item)) return MenuItemSearch::failed;
        if (item.wID == id) {
            parent = menu;
            position = static_cast<UINT>(i);
            result = item;
            return MenuItemSearch::found;
        }
        if (item.hSubMenu) {
            auto child = find_menu_item(item.hSubMenu, id, parent, position, result);
            if (child != MenuItemSearch::missing) return child;
        }
    }
    return MenuItemSearch::missing;
}

struct PopupSearch {
    RECT row;
    HWND window = nullptr;
};

BOOL CALLBACK find_popup_window(HWND window, LPARAM parameter) {
    auto& search = *reinterpret_cast<PopupSearch*>(parameter);
    if (!IsWindowVisible(window)) return TRUE;
    wchar_t name[16]{};
    if (!GetClassNameW(window, name, static_cast<int>(std::size(name))) ||
        wcscmp(name, L"#32768") != 0) return TRUE;
    RECT bounds{};
    if (!GetWindowRect(window, &bounds)) return TRUE;
    if (search.row.left >= bounds.left && search.row.top >= bounds.top &&
        search.row.right <= bounds.right && search.row.bottom <= bounds.bottom) {
        search.window = window;
        return FALSE;
    }
    return TRUE;
}

void redraw_submenu_arrow(Tray& tray, UINT id) {
    if (!tray.tracking || !tray.menu) return;
    DpiScope dpi(tray.window);
    if (!dpi.previous) {
        shell_error("Configure tray submenu DPI");
        tray.emit(0, wb_error.c_str());
        return;
    }
    HMENU parent = nullptr;
    UINT position = 0;
    MENUITEMINFOW item{sizeof(item)};
    auto search = find_menu_item(tray.menu->handle, id, parent, position, item);
    if (search == MenuItemSearch::failed) {
        shell_error("Find tray submenu item");
        tray.emit(0, wb_error.c_str());
        return;
    }
    if (search == MenuItemSearch::missing || !item.hSubMenu) return;
    RECT row{};
    if (!GetMenuItemRect(tray.window, parent, position, &row)) return;
    PopupSearch popup{row};
    EnumThreadWindows(GetCurrentThreadId(), find_popup_window, reinterpret_cast<LPARAM>(&popup));
    HWND popup_window = popup.window;
    if (!popup_window) return;
    POINT top_left{row.left, row.top};
    POINT bottom_right{row.right, row.bottom};
    if (!ScreenToClient(popup_window, &top_left) || !ScreenToClient(popup_window, &bottom_right)) {
        shell_error("Locate tray submenu arrow"); tray.emit(0, wb_error.c_str()); return;
    }
    row = {top_left.x, top_left.y, bottom_right.x, bottom_right.y};
    const int center_y = (row.top + row.bottom) / 2;
    RECT patch{row.right - scale(popup_window, 22), center_y - scale(popup_window, 7),
        row.right - scale(popup_window, 2), center_y + scale(popup_window, 7)};
    HDC dc = GetDC(popup_window);
    if (!dc) { shell_error("Get tray submenu drawing context"); tray.emit(0, wb_error.c_str()); return; }
    int saved = SaveDC(dc);
    bool selected = (item.fState & MFS_HILITE) != 0;
    bool disabled = (item.fState & (MFS_DISABLED | MFS_GRAYED)) != 0;
    HBRUSH background = CreateSolidBrush(tray.dark ? RGB(38, 39, 36) : RGB(255, 255, 255));
    if (!saved || !background) {
        if (saved) RestoreDC(dc, saved);
        if (background) DeleteObject(background);
        ReleaseDC(popup_window, dc);
        tray.emit(0, "Cannot create tray submenu arrow drawing resources."); return;
    }
    bool ok = FillRect(dc, &patch, background) != 0;
    Gdiplus::Status status = Gdiplus::Ok;
    if (ok && selected) {
        RECT highlight = row;
        InflateRect(&highlight, -scale(popup_window, 4), -scale(popup_window, 2));
        if (IntersectClipRect(dc, patch.left, patch.top, patch.right, patch.bottom) == ERROR)
            ok = false;
        else
            status = draw_highlight(dc, highlight, scale(popup_window, 8), tray.dark);
    }
    if (ok && status == Gdiplus::Ok) {
        status = draw_menu_glyph(dc, menu_text_color(tray.dark, selected, disabled),
            static_cast<float>(row.right - scale(popup_window, 12)),
            static_cast<float>(center_y), GetDpiForWindow(popup_window), true);
    }
    RestoreDC(dc, saved);
    DeleteObject(background);
    ReleaseDC(popup_window, dc);
    if (status != Gdiplus::Ok) {
        std::string error = "Draw tray submenu arrow failed (GDI+ " +
            std::to_string(static_cast<int>(status)) + ").";
        tray.emit(0, error.c_str());
    } else if (!ok) {
        tray.emit(0, "Cannot draw tray submenu arrow.");
    }
}

bool add_icon(Tray& tray) {
    if (!Shell_NotifyIconW(NIM_ADD, &tray.data)) {
        shell_error("Add notification icon; a desktop notification area is required");
        return false;
    }
    tray.data.uVersion = NOTIFYICON_VERSION_4;
    if (!Shell_NotifyIconW(NIM_SETVERSION, &tray.data)) {
        Shell_NotifyIconW(NIM_DELETE, &tray.data);
        shell_error("Set notification icon version");
        return false;
    }
    return true;
}

void cancel_click(Tray& tray) {
    KillTimer(tray.window, click_timer);
    tray.pending_click = false;
}

struct MenuSelection {
    Tray& tray;
    Menu& menu;
    UINT command = 0;
};

thread_local MenuSelection* active_selection = nullptr;

UINT selected_command(Tray& tray, HMENU menu, const POINT* point) {
    const int hit = point ? MenuItemFromPoint(tray.window, menu, *point) : -1;
    for (int index = 0; index < GetMenuItemCount(menu); ++index) {
        MENUITEMINFOW item{sizeof(item)};
        item.fMask = MIIM_STATE | MIIM_FTYPE | MIIM_ID | MIIM_SUBMENU;
        if (!GetMenuItemInfoW(menu, index, TRUE, &item)) {
            shell_error("Read selected tray menu item");
            tray.emit(0, wb_error.c_str());
            return 0;
        }
        if (item.hSubMenu && !(item.fState & (MFS_DISABLED | MFS_GRAYED)) &&
            (point || (item.fState & MFS_HILITE))) {
            const UINT child = selected_command(tray, item.hSubMenu, point);
            if (child) return child;
        } else if ((point ? index == hit : (item.fState & MFS_HILITE) != 0) &&
            !(item.fType & MFT_SEPARATOR) && !(item.fState & (MFS_DISABLED | MFS_GRAYED)) &&
            tray.commands.count(item.wID)) {
            return item.wID;
        }
    }
    return 0;
}

LRESULT CALLBACK selection_filter(int code, WPARAM wparam, LPARAM lparam) {
    if (code == MSGF_MENU && active_selection) {
        auto& selection = *active_selection;
        const auto& message = *reinterpret_cast<MSG*>(lparam);
        const bool mouse = message.message == WM_LBUTTONUP || message.message == WM_RBUTTONUP;
        const bool keyboard = message.message == WM_KEYDOWN && message.wParam == VK_RETURN;
        if (mouse || keyboard) {
            DpiScope dpi(selection.tray.window);
            if (!dpi.previous) {
                shell_error("Configure selected tray menu DPI");
                selection.tray.emit(0, wb_error.c_str());
            } else {
                const UINT command = selected_command(selection.tray, selection.menu.handle, mouse ? &message.pt : nullptr);
                if (command) {
                    // End the modal menu without letting User32 create its selected-row fade window.
                    if (!EndMenu()) {
                        shell_error("Close selected tray menu");
                        selection.tray.emit(0, wb_error.c_str());
                    } else {
                        selection.command = command;
                        return 1;
                    }
                }
            }
        }
    }
    return CallNextHookEx(nullptr, code, wparam, lparam);
}

void popup(Tray& tray) {
    if (!tray.menu || tray.tracking || !tray.alive) return;
    // A host timer can replace the menu or dispose the icon inside the modal menu loop.
    auto owner = tray.shared_from_this();
    auto menu = tray.menu;
    POINT position{};
    if (!GetCursorPos(&position)) { shell_error("Get tray menu position"); tray.emit(0, wb_error.c_str()); return; }
    MenuSelection selection{tray, *menu};
    HHOOK filter = nullptr;
    if (tray.themed) {
        filter = SetWindowsHookExW(WH_MSGFILTER, selection_filter, nullptr, GetCurrentThreadId());
        if (!filter) { shell_error("Install tray menu selection filter"); tray.emit(0, wb_error.c_str()); return; }
    }
    auto* previous_selection = active_selection;
    active_selection = tray.themed ? &selection : nullptr;
    SetForegroundWindow(tray.window);
    tray.tracking = true;
    tray.rounded_popup = nullptr;
    // Popup animation and selected-row fade are separate User32 effects.
    const UINT flags = TPM_RETURNCMD | TPM_RIGHTBUTTON | (tray.themed ? TPM_NOANIMATION : 0);
    const UINT native_command = TrackPopupMenuEx(menu->handle, flags,
        position.x, position.y, tray.window, nullptr);
    active_selection = previous_selection;
    if (filter && !UnhookWindowsHookEx(filter)) {
        shell_error("Remove tray menu selection filter");
        tray.emit(0, wb_error.c_str());
    }
    tray.tracking = false;
    const UINT command = selection.command ? selection.command : native_command;
    if (tray.alive && tray.menu == menu && command && tray.commands.count(static_cast<int>(command)))
        tray.emit(static_cast<int>(command));
    if (tray.window) PostMessageW(tray.window, WM_NULL, 0, 0);
}

LRESULT CALLBACK tray_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    static const UINT taskbar_created = RegisterWindowMessageW(L"TaskbarCreated");
    auto* tray = reinterpret_cast<Tray*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (message == WM_NCCREATE) {
        tray = static_cast<Tray*>(reinterpret_cast<CREATESTRUCTW*>(lparam)->lpCreateParams);
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(tray));
    }
    if (tray) {
        if (message == arrow_message) {
            redraw_submenu_arrow(*tray, static_cast<UINT>(lparam));
            return 0;
        }
        if (message == WM_ENTERIDLE && wparam == MSGF_MENU && tray->themed) {
            HWND popup_window = reinterpret_cast<HWND>(lparam);
            if (popup_window && popup_window != tray->rounded_popup) {
                RECT bounds{};
                if (!GetWindowRect(popup_window, &bounds)) {
                    shell_error("Read tray popup bounds"); tray->emit(0, wb_error.c_str());
                } else {
                    int radius = scale(popup_window, 16);
                    HRGN region = CreateRoundRectRgn(0, 0, bounds.right - bounds.left + 1,
                        bounds.bottom - bounds.top + 1, radius, radius);
                    if (!region || !SetWindowRgn(popup_window, region, TRUE)) {
                        if (region) DeleteObject(region);
                        shell_error("Round tray popup corners"); tray->emit(0, wb_error.c_str());
                    } else {
                        // The explicit region also supplies rounded corners on Windows 10.
                        DWORD corners = 2;
                        DwmSetWindowAttribute(popup_window, 33, &corners, sizeof(corners));
                        tray->rounded_popup = popup_window;
                    }
                }
            }
        }
        if (message == WM_MEASUREITEM) {
            auto* item = reinterpret_cast<MEASUREITEMSTRUCT*>(lparam);
            if (item->CtlType == ODT_MENU) {
                item->itemWidth = 0;
                item->itemHeight = scale(window, tray->themed ? 28 : 32);
                if (tray->themed && item->itemData) {
                    const auto* label = reinterpret_cast<const Menu::Label*>(item->itemData);
                    HDC dc = GetDC(window);
                    NONCLIENTMETRICSW metrics{sizeof(metrics)};
                    if (!dc || !SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof(metrics),
                            &metrics, 0, GetDpiForWindow(window))) {
                        if (dc) ReleaseDC(window, dc);
                        shell_error("Measure tray menu font"); tray->emit(0, wb_error.c_str()); return TRUE;
                    }
                    HFONT font = CreateFontIndirectW(&metrics.lfMenuFont);
                    if (!font) {
                        ReleaseDC(window, dc);
                        shell_error("Create tray measurement font"); tray->emit(0, wb_error.c_str()); return TRUE;
                    }
                    HGDIOBJ previous = SelectObject(dc, font);
                    SIZE size{};
                    GetTextExtentPoint32W(dc, label->text.c_str(), static_cast<int>(label->text.size()), &size);
                    SelectObject(dc, previous);
                    DeleteObject(font);
                    ReleaseDC(window, dc);
                    item->itemWidth = std::max<LONG>(scale(window, 120), size.cx + scale(window, 60));
                    item->itemHeight = std::max(item->itemHeight, static_cast<UINT>(size.cy + scale(window, 8)));
                }
                return TRUE;
            }
        }
        if (message == WM_DRAWITEM) {
            const auto* item = reinterpret_cast<const DRAWITEMSTRUCT*>(lparam);
            if (item->CtlType == ODT_MENU) {
                if (tray->themed) draw_menu_item(*tray, *item);
                return TRUE;
            }
        }
        if (message == taskbar_created && taskbar_created != 0) {
            if (!add_icon(*tray)) tray->emit(0, wb_error.c_str());
            return 0;
        }
        if (message == tray_message) {
            const auto notification = LOWORD(lparam);
            if (notification == WM_LBUTTONDOWN)
                tray->suppress_select = false;
            else if (notification == WM_LBUTTONDBLCLK && tray->double_click) {
                cancel_click(*tray);
                tray->suppress_select = true;
                tray->emit(-1);
            } else if (notification == NIN_SELECT) {
                if (tray->suppress_select) {
                    tray->suppress_select = false;
                } else if (tray->double_click) {
                    if (!SetTimer(window, click_timer, GetDoubleClickTime(), nullptr)) {
                        shell_error("Schedule tray single click");
                        tray->emit(0, wb_error.c_str());
                    } else tray->pending_click = true;
                } else popup(*tray);
            } else if (notification == WM_CONTEXTMENU || notification == NIN_KEYSELECT) {
                cancel_click(*tray);
                tray->suppress_select = false;
                popup(*tray);
            }
            return 0;
        }
        if (message == WM_TIMER && wparam == click_timer) {
            bool pending = tray->pending_click;
            cancel_click(*tray);
            if (pending) popup(*tray);
            return 0;
        }
        if (message == WM_COMMAND) {
            const int id = static_cast<int>(wparam);
            if (tray->commands.count(id)) tray->emit(id);
            return 0;
        }
        if (message == WM_NCDESTROY)
            SetWindowLongPtrW(window, GWLP_USERDATA, 0);
    }
    return DefWindowProcW(window, message, wparam, lparam);
}

HICON load_icon(const char* path) {
    if (*path) return static_cast<HICON>(LoadImageW(nullptr, wide(path).c_str(), IMAGE_ICON,
        GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_LOADFROMFILE));
    return CopyIcon(LoadIconW(nullptr, IDI_APPLICATION));
}
}

WB_EXPORT void* WB_CALL wb_tray_create(const char* tooltip, const char* icon_path,
    int, wb_callback callback, void* context) {
    DpiScope dpi;
    if (!dpi.previous) { shell_error("Configure tray DPI awareness"); return nullptr; }
    static const ATOM window_class = [] {
        WNDCLASSW type{};
        type.hInstance = GetModuleHandleW(nullptr);
        type.lpfnWndProc = tray_proc;
        type.lpszClassName = L"WPFDevelopersTrayHost";
        return RegisterClassW(&type);
    }();
    if (!window_class) { shell_error("Register tray window class"); return nullptr; }
    auto tray = std::make_shared<Tray>();
    tray->callback = callback;
    tray->context = context;
    tray->icon = load_icon(icon_path);
    if (!tray->icon) { shell_error("Load tray icon (.ico required)"); return nullptr; }
    tray->window = CreateWindowExW(WS_EX_TOOLWINDOW, MAKEINTATOM(window_class), L"", WS_POPUP,
        0, 0, 0, 0, nullptr, nullptr, GetModuleHandleW(nullptr), tray.get());
    if (!tray->window) {
        shell_error("Create tray event window");
        DestroyIcon(tray->icon);
        return nullptr;
    }
    auto& data = tray->data;
    data.cbSize = sizeof(data);
    data.hWnd = tray->window;
    data.uID = 1;
    data.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP | NIF_SHOWTIP;
    data.uCallbackMessage = tray_message;
    data.hIcon = tray->icon;
    wcsncpy_s(data.szTip, wide(tooltip).c_str(), _TRUNCATE);
    if (!add_icon(*tray)) {
        DestroyWindow(tray->window);
        DestroyIcon(tray->icon);
        return nullptr;
    }
    return new TrayOwner(std::move(tray));
}

WB_EXPORT int WB_CALL wb_tray_set_menu(void* value, const wb_tray_menu_item* items, int count) {
    if (!validate_tray_menu(items, count)) return 0;
    auto& tray = tray_state(value);
    auto next = std::make_shared<Menu>();
    HMENU root = next->handle;
    if (!root) return shell_error("Create tray menu");
    std::unordered_map<int, HMENU> parents{{0, root}};
    std::unordered_set<int> commands;
    for (int i = 0; i < count; ++i) {
        const auto& item = items[i];
        const auto parent = parents.find(item.parent_id);
        if (parent == parents.end()) return fail("Invalid tray submenu parent.");
        bool has_children = i + 1 < count && items[i + 1].parent_id == item.id;
        HMENU submenu = has_children ? CreatePopupMenu() : nullptr;
        if (has_children && !submenu) return shell_error("Create tray submenu");
        MENUITEMINFOW info{sizeof(info)};
        info.fMask = MIIM_FTYPE | MIIM_STATE | MIIM_ID;
        info.fType = item.flags & 1 ? MFT_SEPARATOR : MFT_STRING;
        info.fState = (item.flags & 2 ? MFS_ENABLED : MFS_DISABLED) |
            (item.flags & 8 ? MFS_CHECKED : MFS_UNCHECKED);
        info.wID = item.id;
        auto label = wide(item.text);
        if (!(item.flags & 1)) {
            info.fMask |= MIIM_STRING | MIIM_BITMAP;
            info.dwTypeData = label.data();
            info.hbmpItem = HBMMENU_CALLBACK;
            auto text = std::make_unique<Menu::Label>(Menu::Label{label, has_children});
            info.fMask |= MIIM_DATA;
            info.dwItemData = reinterpret_cast<ULONG_PTR>(text.get());
            next->labels.emplace(item.id, std::move(text));
        }
        if (submenu) { info.fMask |= MIIM_SUBMENU; info.hSubMenu = submenu; }
        if (!InsertMenuItemW(parent->second, GetMenuItemCount(parent->second), TRUE, &info)) {
            if (submenu) DestroyMenu(submenu);
            return shell_error("Insert tray menu item");
        }
        if (submenu) parents.emplace(item.id, submenu);
        else if (!(item.flags & 1) && (item.flags & 2)) commands.insert(item.id);
    }
    if (tray.themed && !apply_theme(tray, *next)) return shell_error("Apply tray menu theme");
    if (tray.tracking) EndMenu();
    tray.menu = std::move(next);
    tray.commands = std::move(commands);
    return 1;
}

WB_EXPORT int WB_CALL wb_tray_set_double_click(void* value, int enabled) {
    auto& tray = tray_state(value);
    cancel_click(tray);
    tray.suppress_select = false;
    tray.double_click = enabled != 0;
    return 1;
}

WB_EXPORT int WB_CALL wb_tray_set_menu_theme(void* value, int dark) {
    auto& tray = tray_state(value);
    if (dark != 0 && dark != 1) return fail("Tray menu theme must be light (0) or dark (1).");
    if (tray.tracking) EndMenu();
    tray.themed = true;
    tray.dark = dark != 0;
    if (tray.menu && !apply_theme(tray, *tray.menu)) return shell_error("Apply tray menu theme");
    return 1;
}

WB_EXPORT int WB_CALL wb_tray_set_tooltip(void* value, const char* tooltip) {
    auto& tray = tray_state(value);
    auto next = tray.data;
    next.uFlags = NIF_TIP | NIF_SHOWTIP;
    wcsncpy_s(next.szTip, wide(tooltip).c_str(), _TRUNCATE);
    if (!Shell_NotifyIconW(NIM_MODIFY, &next)) return shell_error("Update tray tooltip");
    wcsncpy_s(tray.data.szTip, next.szTip, _TRUNCATE);
    return 1;
}

WB_EXPORT int WB_CALL wb_tray_set_icon(void* value, const char* icon_path, int) {
    auto& tray = tray_state(value);
    DpiScope dpi(tray.window);
    if (!dpi.previous) return shell_error("Configure tray icon DPI context");
    HICON icon = load_icon(icon_path);
    if (!icon) return shell_error("Load tray icon (.ico required)");
    auto next = tray.data;
    next.uFlags = NIF_ICON;
    next.hIcon = icon;
    if (!Shell_NotifyIconW(NIM_MODIFY, &next)) {
        DestroyIcon(icon);
        return shell_error("Update tray icon");
    }
    DestroyIcon(tray.icon);
    tray.icon = icon;
    tray.data.hIcon = icon;
    return 1;
}

WB_EXPORT void WB_CALL wb_tray_destroy(void* value) {
    auto& tray = tray_state(value);
    tray.alive = false;
    if (tray.tracking) EndMenu();
    Shell_NotifyIconW(NIM_DELETE, &tray.data);
    DestroyWindow(tray.window);
    tray.window = nullptr;
    tray.menu.reset();
    DestroyIcon(tray.icon);
    delete static_cast<TrayOwner*>(value);
}
