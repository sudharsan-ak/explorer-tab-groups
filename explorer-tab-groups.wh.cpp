// ==WindhawkMod==
// @id              explorer-tab-groups
// @name            Explorer Tab Groups
// @description     Stage 5C: native group and tab drag-and-drop
// @version         0.6.2
// @author          sudharsan-ak
// @github          https://github.com/sudharsan-ak/explorer-tab-groups
// @include         explorer.exe
// @architecture    x86-64
// @compilerOptions -lole32 -lruntimeobject -loleaut32 -lgdi32 -ladvapi32
// ==/WindhawkMod==

// ==WindhawkModReadme==
/*
# Explorer Tab Groups - Stage 5C

Experimental in-memory tab grouping. Disable other XAML diagnostics consumers
(including UWPSpy and File Explorer Styler) before testing.
Adds a native Groups dropdown to the existing Explorer tab strip.
Create named, colored groups from Groups or the native tab context menu.
Colored group chips and tab accents reflect window-local membership.
Click a chip to expand or collapse; tabs are hidden, never closed.
Right-click a chip for group actions and a selectable list of its native tabs.
Group headers are placed at the position of their first native member when possible.
Fallback: Groups dropdown and original header area.
Adding a tab to a contiguous existing group attempts one native item move, retaining
its data item identity. The experimental move is limited to the observed Explorer
source type; unsupported plans retain membership without reordering. No tab close,
creation, navigation, source replacement, or synthetic drag is requested.
Drag a group's dedicated grip to either side of another tab or group to move
its existing native items as a block, with its collapsed state retained.
Dragging a native tab within the same window adopts the group of the member
it crosses at the drop position, or leaves a group when crossing an ungrouped tab.
An unchanged or ambiguous native drop leaves membership unchanged.
Cross-window drags remain Explorer-owned; persistence is not implemented.
Equal-width tabs reserve space for the inline group headers where the native
template allows it. When the native tab strip scrolls, arrow buttons in the
Groups header allow horizontal navigation; the Groups menu remains available.
Limit the native tab viewport as well as individual tab widths, reserving the
native add-tab column and a conservative caption-button gutter. Excess tabs
scroll instead of pushing the add-tab button into the window controls.
At least one visible tab is preserved. Stage 5C Windows validation is pending.
Test with disposable tabs and History disabled.
After disabling this test build, restart Explorer before retesting/upgrading.
*/
// ==/WindhawkModReadme==

#include <windhawk_api.h>
#include <windows.h>
#include <unknwn.h>
#include <ocidl.h>
#include <xamlom.h>
#include <winrt/base.h>
#ifdef GetCurrentTime
#undef GetCurrentTime
#endif
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.ApplicationModel.DataTransfer.h>
#include <winrt/Microsoft.UI.Dispatching.h>
#include <winrt/Microsoft.UI.Xaml.h>
#include <winrt/Microsoft.UI.Xaml.Input.h>
#include <winrt/Microsoft.UI.Input.h>
#include <winrt/Microsoft.UI.Xaml.Controls.h>
#include <winrt/Microsoft.UI.Xaml.Controls.Primitives.h>
#include <winrt/Microsoft.UI.Xaml.Data.h>
#include <winrt/Microsoft.UI.Xaml.Markup.h>
#include <winrt/Microsoft.UI.Xaml.Media.h>
#include <winrt/Microsoft.UI.Xaml.Automation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.UI.h>
#include <algorithm>
#include <utility>
#include <cmath>
#include <cstdint>
#include <memory>
#include <vector>
#include <atomic>
#include <cwchar>
#include <mutex>
#include <string>
#include <unordered_map>

namespace {
constexpr CLSID kTap = {0x3d094277, 0x8fba, 0x4e3f,
                        {0xb9, 0x21, 0x08, 0x21, 0xcb, 0x61, 0xf2, 0xc8}};
HANDLE g_stop = nullptr;
HANDLE g_worker = nullptr;
std::atomic<bool> g_stopping{false};
std::atomic<bool> g_detached{false};
std::atomic<bool> g_advised{false};
std::atomic<HRESULT> g_cleanup{S_FALSE};
std::mutex g_logLock;
std::mutex g_serviceLock;
// Keep the diagnostics service alive only while the experiment is running.
winrt::com_ptr<IVisualTreeService3> g_service;

// Guard logger lifetime if diagnostics teardown takes longer than expected.
#define ETG_LOG(...) do { \
    std::lock_guard<std::mutex> lock(g_logLock); \
    if (!g_stopping.load()) Wh_Log(__VA_ARGS__); \
} while (false)

BOOL CALLBACK FindVisibleExplorer(HWND hwnd, LPARAM data) {
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid != GetCurrentProcessId() || !IsWindowVisible(hwnd)) return TRUE;
    wchar_t cls[64]{};
    if (GetClassNameW(hwnd, cls, ARRAYSIZE(cls)) &&
        std::wcscmp(cls, L"CabinetWClass") == 0) {
        *reinterpret_cast<bool*>(data) = true;
        return FALSE;
    }
    return TRUE;
}

bool HasVisibleExplorer() {
    bool found = false;
    EnumWindows(FindVisibleExplorer, reinterpret_cast<LPARAM>(&found));
    return found;
}


namespace x = winrt::Microsoft::UI::Xaml;
namespace c = winrt::Microsoft::UI::Xaml::Controls;
namespace d = winrt::Microsoft::UI::Dispatching;
using Inspectable = winrt::Windows::Foundation::IInspectable;

constexpr wchar_t kGroupsXaml[] = LR"XAML(
<DropDownButton xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation"
 Height="28" Margin="8,0,6,0" Padding="8,2" CornerRadius="6"
 VerticalAlignment="Center" Background="{ThemeResource SolidBackgroundFillColorSecondaryBrush}"
 Foreground="{ThemeResource TextFillColorPrimaryBrush}" BorderThickness="0">
 <StackPanel Orientation="Horizontal" Spacing="6">
  <FontIcon Glyph="&#xE8B7;" FontSize="14" Foreground="{ThemeResource TextFillColorPrimaryBrush}"/>
  <TextBlock Text="Groups" FontSize="12" Foreground="{ThemeResource TextFillColorPrimaryBrush}"/>
 </StackPanel>
 <DropDownButton.Flyout>
  <MenuFlyout Placement="BottomEdgeAlignedLeft"/>
 </DropDownButton.Flyout>
</DropDownButton>)XAML";

// The weak references are resolved only on their owning XAML UI thread.
// The thread-safe dispatcher is used for install and cleanup.
struct Group {
    uint64_t id = 0;
    std::wstring name;
    unsigned color = 0;
    std::vector<winrt::weak_ref<Inspectable>> members;
    bool collapsed = false;
};

struct ContextMenuRecord {
    winrt::weak_ref<c::MenuFlyout> menu;
    winrt::event_token opening{};
    std::vector<winrt::weak_ref<c::MenuFlyoutItemBase>> inserted;
};

struct HiddenTab {
    winrt::weak_ref<Inspectable> item;
    winrt::weak_ref<c::TabViewItem> container;
};
struct TabAccent {
    winrt::weak_ref<c::Grid> root;
    winrt::weak_ref<c::Border> marker;
    winrt::weak_ref<c::TabViewItem> container;
    unsigned color = 0;
};

struct ChipMenu {
    winrt::weak_ref<c::MenuFlyout> menu;
    winrt::event_token opening{};
};
struct MemberTitle {
    winrt::weak_ref<Inspectable> item;
    std::wstring name;
};

struct ChipVisual {
    uint64_t id;
    winrt::weak_ref<c::Button> button;
    winrt::weak_ref<c::Border> grip;
};

struct InlineSlot {
    uint64_t id;
    winrt::weak_ref<c::TabViewItem> anchor;
    winrt::weak_ref<c::Button> button;
    double offset = 0, width = 0;
    bool trailing = false;
};
struct OwnedMargin {
    winrt::weak_ref<c::TabViewItem> tab;
    x::Thickness original{}, applied{};
};

struct OwnedTabWidth {
    winrt::weak_ref<c::TabViewItem> tab;
    double original = 0, applied = 0;
};

// A column can already have a native numeric MaxWidth. Retain the last
// observed native value and restore it only if our exact cap still owns it.
struct OwnedColumnLimit {
    winrt::weak_ref<c::ColumnDefinition> column;
    Inspectable previous{nullptr};
    double nativeMax = 0, applied = 0;
};

struct OwnedListLimit {
    winrt::weak_ref<x::FrameworkElement> list;
    double original = 0, applied = 0;
};

struct NativeLayoutMetrics {
    double viewWidth = 0;
    double meanTabWidth = 0;
    unsigned visibleCount = 0;
};

struct HeaderRecord {
    winrt::weak_ref<c::TabView> tab;
    winrt::weak_ref<c::DropDownButton> button;
    d::DispatcherQueue queue{nullptr};
    std::vector<Group> groups;
    uint64_t nextGroupId = 1;
    std::atomic<HWND> dialog{nullptr};
    winrt::event_token openingToken{};
    bool openingRegistered = false;
    std::vector<std::shared_ptr<ContextMenuRecord>> contextMenus;
    winrt::weak_ref<c::StackPanel> header;
    winrt::weak_ref<c::StackPanel> chips;
    winrt::weak_ref<c::ScrollViewer> chipScroll;
    std::vector<HiddenTab> hidden;
    std::vector<TabAccent> accents;
    std::vector<ChipMenu> chipMenus;
    std::vector<MemberTitle> memberTitles;
    std::wstring chipSignature;
    winrt::event_token selectionToken{}, itemsToken{};
    bool selectionRegistered = false, itemsRegistered = false;
    bool visualPending = false;
    std::vector<ChipVisual> chipVisuals;
    uint64_t dragGroup = 0;
    uint32_t dragPointer = 0;
    float dragStartX = 0;
    winrt::weak_ref<c::Border> dragGrip;
    winrt::event_token nativeDragStart{}, nativeDragComplete{}, nativeDragOutside{};
    bool nativeDragStartRegistered = false, nativeDragCompleteRegistered = false, nativeDragOutsideRegistered = false;
    winrt::weak_ref<c::Grid> inlineHost;
    winrt::weak_ref<x::FrameworkElement> inlineList;
    winrt::weak_ref<c::Canvas> inlineCanvas;
    std::vector<InlineSlot> inlineSlots;
    std::vector<OwnedMargin> inlineMargins;
    std::vector<OwnedTabWidth> inlineWidths;
    OwnedColumnLimit columnLimit;
    OwnedListLimit listLimit;
    bool viewportUnavailable = false;
    bool viewportTemplateLogged = false;
    double safeViewportWidth = 0;
    winrt::weak_ref<c::ScrollViewer> inlineScroll;
    winrt::weak_ref<c::Button> scrollBack, scrollForward;
    winrt::event_token scrollViewToken{};
    bool scrollViewRegistered = false;
    bool scrollViewUnavailable = false;
    bool inlineWidthUnavailable = false;
    bool scrollOverflow = false;
    unsigned offscreenHeaders = 0;
    winrt::event_token inlineLayoutToken{};
    bool inlineLayoutRegistered = false;
    bool inlineBusy = false;
    bool inlineUnavailable = false;
    bool inlineMissingLogged = false;
    uint64_t pendingOrderGroup = 0;
    winrt::weak_ref<Inspectable> pendingOrderAnchor;
    winrt::weak_ref<Inspectable> pendingOrderAdded;
    // Whole-group pointer drags queue a verified source snapshot and insertion boundary.
    uint64_t pendingBlockGroup = 0;
    size_t pendingBlockBoundary = 0;
    std::vector<winrt::weak_ref<Inspectable>> pendingBlockBefore;
    bool groupBatchBusy = false;
    std::vector<winrt::weak_ref<Inspectable>> nativeDragBefore;
    std::vector<uint64_t> nativeDragMemberships;
    winrt::weak_ref<Inspectable> nativeDraggedItem;
    bool nativeDragAccepted = false;
    bool nativeDragLeftWindow = false;
    bool nativeOrderProbe = false;
    bool nativeOrderProbeReady = false;
    unsigned nativeDragChanges = 0;
    // Each existing native item move is verified individually, including in group batches.
    bool nativeAutoBusy = false;
    bool nativeAutoDisabled = false;
    unsigned nativeAutoChanges = 0;
    uint32_t nativeAutoFrom = 0, nativeAutoTo = 0;
    bool nativeAutoEventsMatch = false;
    std::vector<winrt::weak_ref<Inspectable>> nativeAutoExpected;
    winrt::weak_ref<Inspectable> nativeAutoSelected;
    // One layout repair after an explicit automatic move, not on every layout event.
    NativeLayoutMetrics nativeLayoutBefore;
    uint64_t nativeLayoutGeneration = 0;
    bool nativeLayoutPending = false;
};

std::mutex g_headersLock;
std::vector<std::shared_ptr<HeaderRecord>> g_headers;
std::atomic<unsigned> g_installed{0};
std::atomic<unsigned> g_removed{0};


constexpr struct GroupColor {
    const wchar_t* name;
    uint8_t r, g, b;
} kColors[] = {
    {L"Blue", 49, 112, 199}, {L"Purple", 142, 83, 194},
    {L"Green", 40, 148, 96}, {L"Orange", 218, 126, 37},
    {L"Red", 206, 67, 73}, {L"Teal", 21, 145, 151},
    {L"Pink", 204, 85, 153}, {L"Gray", 117, 125, 135}
};

bool GroupsActive() { return !g_stopping.load() && !g_detached.load(); }

Group* FindGroup(HeaderRecord& record, uint64_t id) {
    for (auto& group : record.groups) if (group.id == id) return &group;
    return nullptr;
}

std::wstring TrimName(std::wstring name) {
    const auto first = name.find_first_not_of(L" \t\r\n");
    if (first == std::wstring::npos) return {};
    return name.substr(first, name.find_last_not_of(L" \t\r\n") - first + 1);
}

// Resolve membership by the native data item identity, never by location,
// title, or visual index. If the source cannot be enumerated, weak refs
// are retained until they expire rather than guessing that a tab closed.
bool ItemPresent(c::TabView const& tab, Inspectable const& item) {
    if (!item) return false;
    try {
        auto source = tab.TabItemsSource();
        if (source) {
            auto iterable = source.try_as<winrt::Windows::Foundation::Collections::IIterable<Inspectable>>();
            if (!iterable) return true;
            for (auto const& value : iterable) if (value == item) return true;
            return false;
        }
        for (auto const& value : tab.TabItems()) if (value == item) return true;
        return false;
    } catch (...) { return true; }
}

void PruneGroups(HeaderRecord& record, c::TabView const& tab) {
    // During a native move the item is temporarily absent from the source.
    if (record.nativeAutoBusy || record.groupBatchBusy || record.nativeOrderProbe) return;
    for (auto& group : record.groups) {
        group.members.erase(std::remove_if(group.members.begin(), group.members.end(),
            [&](auto const& weak) { return !ItemPresent(tab, weak.get()); }), group.members.end());
    }
}

bool HasMember(Group const& group, Inspectable const& item) {
    if (!item) return false;
    for (auto const& member : group.members) if (member.get() == item) return true;
    return false;
}

void Unassign(HeaderRecord& record, Inspectable const& item) {
    for (auto& group : record.groups)
        group.members.erase(std::remove_if(group.members.begin(), group.members.end(),
            [&](auto const& weak) { return weak.get() == item; }), group.members.end());
}

bool Assign(HeaderRecord& record, uint64_t id, Inspectable const& item, bool arrange = true) {
    auto group = FindGroup(record, id);
    if (!group || !item) return false;
    if (HasMember(*group, item)) return true;
    // Create the weak reference before touching existing membership.
    auto weak = winrt::make_weak(item);
    if (!weak.get()) return false;
    // A context-menu assignment appends to the existing group. A native drag
    // has already placed the data item in its intended slot; keep that order.
    if (arrange) {
        record.pendingOrderGroup = id;
        record.pendingOrderAnchor = group->members.empty() ? weak : group->members.front();
        record.pendingOrderAdded = weak;
    }
    group->members.push_back(weak);
    for (auto& other : record.groups) if (other.id != id) {
        other.members.erase(std::remove_if(other.members.begin(), other.members.end(),
            [&](auto const& member) { return member.get() == item; }), other.members.end());
    }
    ETG_LOG(L"ETG groups: assigned tab to group=%llu", static_cast<unsigned long long>(id));
    return true;
}

std::wstring MemberName(HeaderRecord& record, c::TabView const& tab, Inspectable const& item) {
    // Cache the real native title by identity before hiding the container.
    // A virtualized or temporarily unrealized tab can still be identified.
    std::wstring title;
    try {
        auto container = tab.ContainerFromItem(item);
        if (container) {
            auto name = x::Automation::AutomationProperties::GetName(container);
            if (!name.empty()) title = name.c_str();
            else if (auto nativeTab = container.try_as<c::TabViewItem>()) {
                auto header = winrt::unbox_value_or<winrt::hstring>(nativeTab.Header(), winrt::hstring{});
                if (!header.empty()) title = header.c_str();
            }
        }
    } catch (...) {}
    for (auto& cached : record.memberTitles) if (cached.item.get() == item) {
        if (!title.empty()) cached.name = title;
        return cached.name;
    }
    if (!title.empty()) {
        record.memberTitles.push_back({winrt::make_weak(item), title});
        return title;
    }
    return L"Explorer tab";
}

c::FontIcon ColorIcon(unsigned color) {
    auto const& rgb = kColors[color % ARRAYSIZE(kColors)];
    c::FontIcon icon;
    icon.FontFamily(x::Media::FontFamily(L"Segoe UI Symbol"));
    icon.Glyph(L"\u25CF");
    icon.FontSize(14);
    icon.Foreground(x::Media::SolidColorBrush(winrt::Windows::UI::Color{255, rgb.r, rgb.g, rgb.b}));
    return icon;
}

// Explorer's WinUI root covers only the header. Use an independent native
// modal dialog owned by the actual Explorer window, not that small XAML island.
constexpr WORD kNameEdit = 101;
constexpr WORD kColorFirst = 110;
constexpr WORD kDialogTitle = 120;
constexpr WORD kColorLabel = 121;
constexpr UINT kCancelDialog = WM_APP + 0x3A;

struct GroupDialogState {
    HeaderRecord* record;
    std::wstring name;
    unsigned color;
    bool dark = false;
    HBRUSH background = nullptr;
    HBRUSH editBackground = nullptr;
    HFONT titleFont = nullptr;
    ~GroupDialogState() {
        if (background) DeleteObject(background);
        if (editBackground) DeleteObject(editBackground);
        if (titleFont) DeleteObject(titleFont);
    }
};

void WriteDword(std::vector<WORD>& data, DWORD value) {
    data.push_back(static_cast<WORD>(value));
    data.push_back(static_cast<WORD>(value >> 16));
}
void WriteText(std::vector<WORD>& data, PCWSTR value) {
    while (*value) data.push_back(static_cast<WORD>(*value++));
    data.push_back(0);
}
void WriteControl(std::vector<WORD>& data, DWORD style, DWORD extended,
    WORD left, WORD top, WORD width, WORD height, WORD id, WORD cls, PCWSTR text) {
    // Each standard DLGITEMTEMPLATE starts on a DWORD boundary.
    if (data.size() & 1) data.push_back(0);
    WriteDword(data, style);
    WriteDword(data, extended);
    for (WORD value : {left, top, width, height, id}) data.push_back(value);
    data.push_back(0xFFFF);
    data.push_back(cls); // predefined dialog-control class ordinal
    WriteText(data, text);
    data.push_back(0); // no creation data
}
std::vector<WORD> GroupDialogTemplate(bool editing) {
    std::vector<WORD> data;
    WriteDword(data, WS_POPUP | WS_CLIPCHILDREN | DS_CENTER | DS_SETFONT);
    WriteDword(data, 0);
    for (WORD value : {WORD(14), WORD(0), WORD(0), WORD(232), WORD(126)})
        data.push_back(value);
    data.push_back(0);
    data.push_back(0);
    WriteText(data, editing ? L"Edit group" : L"Create group");
    data.push_back(10);
    WriteText(data, L"Segoe UI");

    constexpr DWORD child = WS_CHILD | WS_VISIBLE;
    constexpr DWORD input = child | WS_TABSTOP;
    WriteControl(data, child, 0, 14, 10, 204, 16, kDialogTitle, 0x82,
                 editing ? L"Edit group" : L"Create group");
    WriteControl(data, child, 0, 14, 33, 204, 10, WORD(-1), 0x82, L"Group name");
    WriteControl(data, input | ES_AUTOHSCROLL | WS_BORDER, 0,
                 14, 46, 204, 16, kNameEdit, 0x81, L"");
    WriteControl(data, child, 0, 14, 70, 204, 10, kColorLabel, 0x82, L"Color");
    for (WORD i = 0; i < ARRAYSIZE(kColors); ++i)
        WriteControl(data, input | BS_OWNERDRAW, 0,
                     WORD(14 + 25 * i), 82, 21, 19, WORD(kColorFirst + i), 0x80, kColors[i].name);
    WriteControl(data, input | BS_OWNERDRAW, 0,
                 112, 106, 51, 16, IDOK, 0x80, editing ? L"Save" : L"Create");
    WriteControl(data, input | BS_OWNERDRAW, 0,
                 168, 106, 50, 16, IDCANCEL, 0x80, L"Cancel");
    return data;
}

// Use the same system preference and neutral palette as the history picker.
bool IsDarkAppTheme() {
    DWORD light = 1, size = sizeof(light);
    RegGetValueW(HKEY_CURRENT_USER,
        L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
        L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &light, &size);
    return light == 0;
}
COLORREF DialogBackground(GroupDialogState const& s) { return s.dark ? RGB(32,32,34) : RGB(255,255,255); }
COLORREF DialogText(GroupDialogState const& s) { return s.dark ? RGB(242,242,244) : RGB(30,30,31); }
COLORREF DialogEdit(GroupDialogState const& s) { return s.dark ? RGB(42,42,45) : RGB(247,248,250); }
COLORREF DialogBorder(GroupDialogState const& s) { return s.dark ? RGB(74,74,77) : RGB(218,220,224); }

void UpdateColorLabel(HWND hwnd, GroupDialogState const& state) {
    auto text = std::wstring(L"Color: ") + kColors[state.color % ARRAYSIZE(kColors)].name;
    SetDlgItemTextW(hwnd, kColorLabel, text.c_str());
}

void DrawGroupControl(GroupDialogState const& s, DRAWITEMSTRUCT const& d) {
    auto dc = d.hDC;
    int saved = SaveDC(dc);
    RECT r = d.rcItem;
    FillRect(dc, &r, s.background);
    SetBkMode(dc, TRANSPARENT);
    const bool swatch = d.CtlID >= kColorFirst && d.CtlID < kColorFirst + ARRAYSIZE(kColors);
    const bool disabled = (d.itemState & ODS_DISABLED) != 0;
    const bool pressed = (d.itemState & ODS_SELECTED) != 0;
    if (swatch) {
        unsigned index = d.CtlID - kColorFirst;
        auto const& color = kColors[index];
        int diameter = (std::min)(r.right-r.left, r.bottom-r.top) - 8;
        int cx = (r.left+r.right)/2, cy = (r.top+r.bottom)/2;
        if (index == s.color) {
            HBRUSH ring = CreateSolidBrush(DialogText(s));
            auto oldBrush = SelectObject(dc, ring);
            auto oldPen = SelectObject(dc, GetStockObject(NULL_PEN));
            Ellipse(dc, cx-diameter/2-4, cy-diameter/2-4, cx+diameter/2+4, cy+diameter/2+4);
            SelectObject(dc, s.background);
            Ellipse(dc, cx-diameter/2-2, cy-diameter/2-2, cx+diameter/2+2, cy+diameter/2+2);
            SelectObject(dc, oldPen);
            SelectObject(dc, oldBrush);
            DeleteObject(ring);
        }
        HBRUSH fill = CreateSolidBrush(RGB(color.r,color.g,color.b));
        auto oldBrush = SelectObject(dc, fill);
        auto oldPen = SelectObject(dc, GetStockObject(NULL_PEN));
        Ellipse(dc, cx-diameter/2, cy-diameter/2, cx+diameter/2, cy+diameter/2);
        SelectObject(dc, oldBrush);
        SelectObject(dc, oldPen);
        DeleteObject(fill);
    } else {
        const bool primary = d.CtlID == IDOK;
        COLORREF fillColor = disabled ? (s.dark ? RGB(57,57,57) : RGB(225,225,225)) :
            primary ? (pressed ? RGB(33,86,160) : RGB(45,105,190)) :
            (s.dark ? RGB(57,57,57) : RGB(240,240,240));
        HBRUSH fill = CreateSolidBrush(fillColor);
        HPEN border = CreatePen(PS_SOLID, 1, fillColor);
        auto oldBrush = SelectObject(dc, fill);
        auto oldPen = SelectObject(dc, border);
        RoundRect(dc, r.left, r.top, r.right, r.bottom, 8, 8);
        SelectObject(dc, oldBrush);
        SelectObject(dc, oldPen);
        DeleteObject(fill);
        DeleteObject(border);
        SetTextColor(dc, primary && !disabled ? RGB(255,255,255) : DialogText(s));
        wchar_t label[32]{};
        GetWindowTextW(d.hwndItem, label, ARRAYSIZE(label));
        auto font = reinterpret_cast<HFONT>(SendMessageW(d.hwndItem, WM_GETFONT, 0, 0));
        if (font) SelectObject(dc, font);
        DrawTextW(dc, label, -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }
    if (d.itemState & ODS_FOCUS) {
        InflateRect(&r, -2, -2);
        DrawFocusRect(dc, &r);
    }
    if (saved) RestoreDC(dc, saved);
}

INT_PTR CALLBACK GroupDialogProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) noexcept {
    auto state = reinterpret_cast<GroupDialogState*>(GetWindowLongPtrW(hwnd, DWLP_USER));
    try {
        if (message == WM_INITDIALOG) {
            state = reinterpret_cast<GroupDialogState*>(lParam);
            if (!state || !GroupsActive()) { EndDialog(hwnd, IDCANCEL); return TRUE; }
            SetWindowLongPtrW(hwnd, DWLP_USER, reinterpret_cast<LONG_PTR>(state));
            state->record->dialog.store(hwnd);
            state->background = CreateSolidBrush(DialogBackground(*state));
            state->editBackground = CreateSolidBrush(DialogEdit(*state));
            auto font = reinterpret_cast<HFONT>(SendMessageW(hwnd, WM_GETFONT, 0, 0));
            LOGFONTW lf{};
            if (font && GetObjectW(font, sizeof(lf), &lf)) {
                lf.lfWeight = FW_SEMIBOLD;
                lf.lfHeight = lf.lfHeight * 13 / 10;
                state->titleFont = CreateFontIndirectW(&lf);
                if (state->titleFont)
                    SendDlgItemMessageW(hwnd, kDialogTitle, WM_SETFONT, reinterpret_cast<WPARAM>(state->titleFont), TRUE);
            }
            RECT bounds{};
            GetWindowRect(hwnd, &bounds);
            RECT unit{0,0,8,8};
            MapDialogRect(hwnd, &unit);
            HRGN region = CreateRoundRectRgn(0, 0, bounds.right-bounds.left+1,
                                           bounds.bottom-bounds.top+1, unit.right, unit.right);
            if (region && !SetWindowRgn(hwnd, region, TRUE)) DeleteObject(region);
            SetDlgItemTextW(hwnd, kNameEdit, state->name.c_str());
            SendDlgItemMessageW(hwnd, kNameEdit, EM_SETLIMITTEXT, 48, 0);
            SendDlgItemMessageW(hwnd, kNameEdit, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(6,6));
            UpdateColorLabel(hwnd, *state);
            SetFocus(GetDlgItem(hwnd, kNameEdit));
            SendDlgItemMessageW(hwnd, kNameEdit, EM_SETSEL, 0, -1);
            return FALSE;
        }
        if (message == WM_NCDESTROY && state) {
            state->record->dialog.store(nullptr);
            return FALSE;
        }
        if (message == WM_CLOSE || message == kCancelDialog) {
            EndDialog(hwnd, IDCANCEL);
            return TRUE;
        }
        if (!state) return FALSE;
        if (message == WM_PAINT) {
            PAINTSTRUCT ps{};
            HDC dc = BeginPaint(hwnd, &ps);
            RECT r{}, unit{0,0,8,8};
            GetClientRect(hwnd, &r);
            MapDialogRect(hwnd, &unit);
            FillRect(dc, &r, state->background);
            HPEN pen = CreatePen(PS_SOLID, 1, DialogBorder(*state));
            if (pen) {
                auto oldPen = SelectObject(dc, pen);
                auto oldBrush = SelectObject(dc, GetStockObject(NULL_BRUSH));
                RoundRect(dc, r.left, r.top, r.right, r.bottom, unit.right, unit.right);
                SelectObject(dc, oldBrush);
                SelectObject(dc, oldPen);
                DeleteObject(pen);
            }
            EndPaint(hwnd, &ps);
            return TRUE;
        }
        if (message == WM_CTLCOLORDLG) return reinterpret_cast<INT_PTR>(state->background);
        if (message == WM_CTLCOLORSTATIC || message == WM_CTLCOLOREDIT) {
            HDC dc = reinterpret_cast<HDC>(wParam);
            SetTextColor(dc, DialogText(*state));
            const bool edit = message == WM_CTLCOLOREDIT;
            SetBkColor(dc, edit ? DialogEdit(*state) : DialogBackground(*state));
            return reinterpret_cast<INT_PTR>(edit ? state->editBackground : state->background);
        }
        if (message == WM_DRAWITEM) {
            auto d = reinterpret_cast<DRAWITEMSTRUCT*>(lParam);
            if (d && d->CtlType == ODT_BUTTON) { DrawGroupControl(*state, *d); return TRUE; }
        }
        if (message != WM_COMMAND) return FALSE;
        const auto id = LOWORD(wParam);
        if (id >= kColorFirst && id < kColorFirst + ARRAYSIZE(kColors) && HIWORD(wParam) == BN_CLICKED) {
            state->color = id-kColorFirst;
            UpdateColorLabel(hwnd, *state);
            for (unsigned i = 0; i < ARRAYSIZE(kColors); ++i)
                InvalidateRect(GetDlgItem(hwnd, kColorFirst+i), nullptr, TRUE);
            return TRUE;
        }
        if (id == kNameEdit && HIWORD(wParam) == EN_CHANGE) {
            wchar_t name[49]{};
            GetDlgItemTextW(hwnd, kNameEdit, name, ARRAYSIZE(name));
            EnableWindow(GetDlgItem(hwnd, IDOK), !TrimName(name).empty());
            return TRUE;
        }
        if (id == IDCANCEL) { EndDialog(hwnd, IDCANCEL); return TRUE; }
        if (id == IDOK) {
            if (!GroupsActive()) { EndDialog(hwnd, IDCANCEL); return TRUE; }
            wchar_t name[49]{};
            GetDlgItemTextW(hwnd, kNameEdit, name, ARRAYSIZE(name));
            auto title = TrimName(name);
            if (title.empty()) return TRUE;
            state->name = std::move(title);
            EndDialog(hwnd, IDOK);
            return TRUE;
        }
    } catch (...) {
        EndDialog(hwnd, IDCANCEL);
        return TRUE;
    }
    return FALSE;
}

HWND ExplorerOwner(HWND hwnd) {
    if (!hwnd) return nullptr;
    HWND root = GetAncestor(hwnd, GA_ROOTOWNER);
    if (!root) return nullptr;
    DWORD pid = 0;
    GetWindowThreadProcessId(root, &pid);
    wchar_t cls[64]{};
    if (pid != GetCurrentProcessId() || !IsWindowVisible(root) ||
        !GetClassNameW(root, cls, ARRAYSIZE(cls)) ||
        std::wcscmp(cls, L"CabinetWClass") != 0) return nullptr;
    return root;
}

void ScheduleVisualRefresh(std::shared_ptr<HeaderRecord> const& record);
void ToggleGroup(std::shared_ptr<HeaderRecord> const& record, uint64_t id);
void QueueSelectMember(std::shared_ptr<HeaderRecord> const& record, uint64_t id,
                       winrt::weak_ref<Inspectable> target);

void EditGroup(std::shared_ptr<HeaderRecord> record, uint64_t id, HWND owner,
               winrt::weak_ref<Inspectable> selectedWeak) {
    try {
        if (!GroupsActive() || record->dialog.load() || !ExplorerOwner(owner)) return;
        auto tab = record->tab.get();
        if (!tab || !tab.XamlRoot()) return;
        auto existing = id ? FindGroup(*record, id) : nullptr;
        if (id && !existing) return;
        if (!id && !ItemPresent(tab, selectedWeak.get())) return;

        GroupDialogState state{record.get(),
            existing ? existing->name : L"Group " + std::to_wstring(record->nextGroupId),
            existing ? existing->color : 0u, IsDarkAppTheme()};
        auto data = GroupDialogTemplate(id != 0);
        INT_PTR result = DialogBoxIndirectParamW(GetModuleHandleW(nullptr),
            reinterpret_cast<const DLGTEMPLATE*>(data.data()), owner,
            GroupDialogProc, reinterpret_cast<LPARAM>(&state));
        record->dialog.store(nullptr);
        if (result == -1) {
            ETG_LOG(L"ETG groups: native dialog failed error=%lu", GetLastError());
            return;
        }
        if (!GroupsActive() || result != IDOK) return;
        if (id) {
            if (auto group = FindGroup(*record, id)) {
                group->name = std::move(state.name);
                group->color = state.color;
            }
        } else {
            auto item = selectedWeak.get();
            if (!item || !ItemPresent(tab, item)) return;
            auto newId = record->nextGroupId++;
            record->groups.push_back(Group{newId, std::move(state.name), state.color, {}});
            try {
                if (!Assign(*record, newId, item)) record->groups.pop_back();
                else ETG_LOG(L"ETG groups: created group=%llu", static_cast<unsigned long long>(newId));
            } catch (...) {
                record->groups.pop_back();
                throw;
            }
        }
        ScheduleVisualRefresh(record);
    } catch (...) {
        record->dialog.store(nullptr);
        ETG_LOG(L"ETG groups: dialog failed 0x%08X", unsigned(winrt::to_hresult()));
    }
}

void QueueEdit(std::shared_ptr<HeaderRecord> const& record, uint64_t id,
               Inspectable const& exactItem = nullptr) {
    winrt::weak_ref<Inspectable> target;
    if (!id) {
        auto tab = record->tab.get();
        if (!tab) return;
        auto item = exactItem ? exactItem : tab.SelectedItem();
        if (!ItemPresent(tab, item)) return;
        target = winrt::make_weak(item);
    }
    HWND owner = ExplorerOwner(GetActiveWindow());
    if (!owner) owner = ExplorerOwner(GetForegroundWindow());
    if (!owner) {
        ETG_LOG(L"ETG groups: no Explorer owner for native dialog");
        return;
    }
    record->queue.TryEnqueue([record, id, owner, target]() {
        if (GroupsActive()) EditGroup(record, id, owner, target);
    });
}

// All callbacks act only on this window's native TabView and in-memory model.
template<class Action>
c::MenuFlyoutItem ActionItem(std::wstring const& text,
    std::shared_ptr<HeaderRecord> const& record, Action action, bool enabled = true) {
    c::MenuFlyoutItem item;
    item.Text(winrt::hstring(text));
    item.IsEnabled(enabled);
    std::weak_ptr<HeaderRecord> weak = record;
    item.Click([weak, action](auto const&, auto const&) {
        if (!GroupsActive()) return;
        try {
            if (auto state = weak.lock()) { action(state); ScheduleVisualRefresh(state); }
        } catch (...) {
            ETG_LOG(L"ETG groups: action failed 0x%08X", unsigned(winrt::to_hresult()));
        }
    });
    return item;
}

// Both the main Groups dropdown and the chip's right-click menu share
// the same actions and identity-based member list.
void BuildGroupActions(std::shared_ptr<HeaderRecord> const& record, uint64_t id,
    winrt::Windows::Foundation::Collections::IVector<c::MenuFlyoutItemBase> const& items) {
    auto tab = record->tab.get();
    if (!GroupsActive() || !tab) return;
    auto group = FindGroup(*record, id);
    if (!group) return;
    auto selected = tab.SelectedItem();
    const bool active = HasMember(*group, selected);
    auto appendAction = [&](c::Symbol symbol, c::MenuFlyoutItem const& item) {
        c::SymbolIcon icon;
        icon.Symbol(symbol);
        item.Icon(icon);
        items.Append(item);
    };
    appendAction(group->collapsed ? c::Symbol::OpenPane : c::Symbol::ClosePane,
        ActionItem(group->collapsed ? L"Expand group" : L"Collapse group", record,
        [id](auto const& state) { ToggleGroup(state, id); }, !group->members.empty()));
    appendAction(active ? c::Symbol::Remove : c::Symbol::Add,
        ActionItem(active ? L"Remove current tab" : L"Add current tab", record,
        [id, active](auto const& state) {
            auto t = state->tab.get();
            if (!t) return;
            auto current = t.SelectedItem();
            if (!current) return;
            auto g = FindGroup(*state, id);
            if (!g) return;
            if (active) {
                if (HasMember(*g, current)) Unassign(*state, current);
            } else Assign(*state, id, current);
        }, bool(selected)));
    appendAction(c::Symbol::Edit, ActionItem(L"Rename / change color", record,
        [id](auto const& state) { QueueEdit(state, id); }));
    appendAction(c::Symbol::ClearSelection, ActionItem(L"Ungroup (keep tabs open)", record,
        [id](auto const& state) {
            auto& groups = state->groups;
            groups.erase(std::remove_if(groups.begin(), groups.end(),
                [id](auto const& g) { return g.id == id; }), groups.end());
        }));
    items.Append(c::MenuFlyoutSeparator());
    // A section label is not a disabled command. Give this one row its
    // own simple template so the native Disabled visual state cannot dim it.
    // All actual menu commands continue using the normal WinUI templates.
    c::MenuFlyoutItem heading{nullptr};
    try {
        heading = x::Markup::XamlReader::Load(LR"XAML(
<MenuFlyoutItem xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation"
    xmlns:x="http://schemas.microsoft.com/winfx/2006/xaml"
    Text="Tabs in group" IsEnabled="False" IsTabStop="False" IsHitTestVisible="False">
    <MenuFlyoutItem.Template>
        <ControlTemplate TargetType="MenuFlyoutItem">
            <Grid x:Name="LayoutRoot" MinHeight="32">
                <TextBlock x:Name="TextBlock" Text="{TemplateBinding Text}"
                    Foreground="{ThemeResource TextFillColorPrimaryBrush}"
                    FontWeight="SemiBold" FontSize="14"
                    Margin="12,0,12,0" VerticalAlignment="Center"/>
            </Grid>
        </ControlTemplate>
    </MenuFlyoutItem.Template>
</MenuFlyoutItem>
)XAML").as<c::MenuFlyoutItem>();
    } catch (...) {
        // Preserve the working member list if a particular Explorer build
        // rejects the custom label template.
        ETG_LOG(L"ETG groups: section label style unavailable 0x%08X", unsigned(winrt::to_hresult()));
        heading = c::MenuFlyoutItem();
        heading.Text(L"Tabs in group");
        heading.IsEnabled(false);
    }
    items.Append(heading);
    bool any = false;
    for (auto const& member : group->members) {
        if (auto item = member.get()) {
            auto title = MemberName(*record, tab, item);
            if (item == selected) title += L" \u2713";
            auto entry = ActionItem(title, record, [id, member](auto const& state) {
                QueueSelectMember(state, id, member);
            });
            c::SymbolIcon folder;
            folder.Symbol(c::Symbol::Folder);
            entry.Icon(folder);
            items.Append(entry);
            any = true;
        }
    }
    if (!any) {
        c::MenuFlyoutItem empty;
        empty.Text(L"No tabs in group");
        empty.IsEnabled(false);
        items.Append(empty);
    }
}

void BuildGroupsMenu(std::shared_ptr<HeaderRecord> const& record, c::MenuFlyout const& menu) {
    auto tab = record->tab.get();
    if (!GroupsActive() || !tab) return;
    PruneGroups(*record, tab);
    auto selected = tab.SelectedItem();
    auto items = menu.Items();
    items.Clear();
    items.Append(ActionItem(L"Create new group", record,
        [](auto const& state) { QueueEdit(state, 0); }, bool(selected)));
    if (record->groups.empty()) return;
    items.Append(c::MenuFlyoutSeparator());
    for (auto const& group : record->groups) {
        c::MenuFlyoutSubItem sub;
        auto title = group.name + L" (" + std::to_wstring(group.members.size()) + L")";
        if (HasMember(group, selected)) title += L" \u2713";
        sub.Text(winrt::hstring(title));
        sub.Icon(ColorIcon(group.color));
        BuildGroupActions(record, group.id, sub.Items());
        items.Append(sub);
    }
}

void ClearChipMenus(HeaderRecord& record) noexcept {
    for (auto const& entry : record.chipMenus) {
        try {
            if (auto menu = entry.menu.get()) {
                menu.Opening(entry.opening);
                menu.Hide();
                menu.Items().Clear();
            }
        } catch (...) {}
    }
    record.chipMenus.clear();
}

void ConnectChipMenu(std::shared_ptr<HeaderRecord> const& record, c::Button const& chip, uint64_t id) {
    c::MenuFlyout menu;
    std::weak_ptr<HeaderRecord> weak = record;
    const auto token = menu.Opening([weak, id](Inspectable const& sender, Inspectable const&) {
        if (!GroupsActive()) return;
        try {
            auto state = weak.lock();
            if (!state) return;
            auto tab = state->tab.get();
            if (!tab) return;
            PruneGroups(*state, tab);
            auto items = sender.as<c::MenuFlyout>().Items();
            items.Clear();
            BuildGroupActions(state, id, items);
        } catch (...) {
            ETG_LOG(L"ETG groups: chip menu failed 0x%08X", unsigned(winrt::to_hresult()));
        }
    });
    record->chipMenus.push_back({winrt::make_weak(menu), token});
    chip.ContextFlyout(menu);
}

void ConnectGroupsMenu(std::shared_ptr<HeaderRecord> const& record, c::DropDownButton const& button) {
    auto menu = button.Flyout().as<c::MenuFlyout>();
    std::weak_ptr<HeaderRecord> weak = record;
    record->openingToken = menu.Opening([weak](Inspectable const& sender, Inspectable const&) {
        if (!GroupsActive()) return;
        try {
            if (auto state = weak.lock()) BuildGroupsMenu(state, sender.as<c::MenuFlyout>());
        } catch (...) {
            ETG_LOG(L"ETG groups: menu failed 0x%08X", unsigned(winrt::to_hresult()));
        }
    });
    record->openingRegistered = true;
    BuildGroupsMenu(record, menu);
}

// Enumerate the actual native data items, then match the clicked visual
// container back to its identity. Never substitute SelectedItem here.
template<class Visit>
void VisitNativeItems(c::TabView const& tab, Visit visit) {
    auto source = tab.TabItemsSource();
    if (source) {
        auto items = source.try_as<winrt::Windows::Foundation::Collections::IIterable<Inspectable>>();
        if (items) for (auto const& item : items) visit(item);
    } else {
        for (auto const& item : tab.TabItems()) visit(item);
    }
}

// This model operates only on actual TabView data items, not tab titles or paths.
struct NativeVisual {
    Inspectable item{nullptr};
    c::TabViewItem container{nullptr};
    uint64_t groupId = 0;
};

std::vector<NativeVisual> SnapshotTabs(HeaderRecord& record, c::TabView const& tab) {
    std::vector<NativeVisual> out;
    VisitNativeItems(tab, [&](Inspectable const& item) {
        if (!item) return;
        uint64_t id = 0;
        for (auto const& group : record.groups)
            if (HasMember(group, item)) { id = group.id; break; }
        out.push_back({item, tab.ContainerFromItem(item).try_as<c::TabViewItem>(), id});
    });
    return out;
}

// Pure, stable ordering. Keep all unrelated tabs in their original relative
// order. The existing group's first member retains its position relative to
// unrelated tabs, even when the newly assigned tab was originally to its left.
// Existing members preserve their native order; the added tab goes to the end.
std::vector<size_t> PlanContiguousOrder(std::vector<uint64_t> const& memberships,
                                       uint64_t group, size_t anchor, size_t added) {
    std::vector<size_t> result;
    if (!group || anchor >= memberships.size() || memberships[anchor] != group ||
        added >= memberships.size() || memberships[added] != group)
        return result;
    for (size_t i = 0; i < memberships.size(); ++i) {
        if (i == anchor) {
            for (size_t j = 0; j < memberships.size(); ++j)
                if (memberships[j] == group && j != added) result.push_back(j);
            result.push_back(added);
        }
        if (memberships[i] != group) result.push_back(i);
    }
    return result;
}

// Only accept permutations realizable by moving the newly assigned item.
// An already scattered group may need more moves; do not attempt those in 5B3.
bool FindSingleAddedMove(std::vector<size_t> const& order, size_t added, size_t& destination) {
    if (added >= order.size()) return false;
    auto it = std::find(order.begin(), order.end(), added);
    if (it == order.end()) return false;
    destination = static_cast<size_t>(it - order.begin());
    size_t expected = 0;
    for (size_t i = 0; i < order.size(); ++i) {
        if (i == destination) continue;
        if (expected == added) ++expected;
        if (expected >= order.size() || order[i] != expected) return false;
        ++expected;
    }
    return true;
}

struct NativeMove {
    size_t from, to;
};

std::vector<size_t> IdentityOrder(size_t size) {
    std::vector<size_t> order;
    order.reserve(size);
    for (size_t i=0;i<size;++i) order.push_back(i);
    return order;
}

bool ApplyIndexMove(std::vector<size_t>& order, NativeMove move) {
    if (move.from >= order.size() || move.to >= order.size() || move.from == move.to) return false;
    auto item = order[move.from];
    order.erase(order.begin()+move.from);
    order.insert(order.begin()+move.to,item);
    return true;
}

struct BlockOrderPlan {
    bool valid = false;
    std::vector<NativeMove> moves;
    std::vector<size_t> order;
};

// Insertion boundary is measured in the ORIGINAL order, between items.
// Always move the source members alone. Preserve their internal order and
// the relative order of every other tab, including hidden group members.
BlockOrderPlan PlanGroupBlockOrder(std::vector<uint64_t> const& memberships,
                                   uint64_t group, size_t boundary) {
    BlockOrderPlan plan;
    const auto n = memberships.size();
    if (!group || boundary > n) return plan;
    size_t first=n,last=n,count=0;
    for (size_t i=0;i<n;++i) if (memberships[i] == group) {
        if (!count) first=i;
        last=i;
        ++count;
    }
    if (!count || last-first+1 != count) return plan; // no split source block
    if (boundary > 0 && boundary < n && memberships[boundary] &&
        memberships[boundary] == memberships[boundary-1] &&
        memberships[boundary] != group) return plan; // no split target block
    plan.valid = true;
    plan.order = IdentityOrder(n);
    if (boundary >= first && boundary <= last+1) return plan;
    if (boundary < first) {
        for (size_t i=0;i<count;++i) plan.moves.push_back({first+i,boundary+i});
    } else {
        for (size_t i=count;i>0;--i) plan.moves.push_back({first+i-1,boundary-count+i-1});
    }
    for (auto move : plan.moves)
        if (!ApplyIndexMove(plan.order,move)) return {};
    return plan;
}

struct TabDropDecision {
    bool valid = false;
    uint64_t group = 0;
};

// Native Explorer has already moved the dragged item. Confirm that the
// final order is a single-item permutation, then use the member crossed at
// the drop position: rightward => previous tab, leftward => next tab. This
// covers single-member groups, adjoining groups and group-edge reorders.
// On a true no-op/cancel or non-single-item reorder do not change membership.
TabDropDecision PlanNativeTabDrop(std::vector<uint64_t> const& memberships,
                                  std::vector<size_t> const& order,size_t dragged) {
    if (order.size() != memberships.size()) return {};
    size_t destination=0;
    if (!FindSingleAddedMove(order,dragged,destination) || destination == dragged) return {};
    size_t crossed = destination > dragged ? destination-1 : destination+1;
    if (crossed >= order.size()) return {};
    return {true,memberships[order[crossed]]};
}

struct PendingTabOrder {
    uint64_t group = 0;
    size_t added = 0;
    std::vector<size_t> order;
    bool changed = false;
};

PendingTabOrder TakeContiguousPlan(HeaderRecord& record, std::vector<NativeVisual> const& visuals) {
    if (!record.pendingOrderGroup) return {};
    auto group = record.pendingOrderGroup;
    auto anchor = record.pendingOrderAnchor.get();
    auto added = record.pendingOrderAdded.get();
    record.pendingOrderGroup = 0;
    record.pendingOrderAnchor = winrt::weak_ref<Inspectable>{};
    record.pendingOrderAdded = winrt::weak_ref<Inspectable>{};
    std::vector<uint64_t> memberships;
    size_t anchorIndex = visuals.size(), addedIndex = visuals.size();
    for (size_t i = 0; i < visuals.size(); ++i) {
        memberships.push_back(visuals[i].groupId);
        if (anchor && visuals[i].item == anchor) anchorIndex = i;
        if (added && visuals[i].item == added) addedIndex = i;
    }
    auto order = PlanContiguousOrder(memberships,group,anchorIndex,addedIndex);
    std::wstring output;
    bool changed = false;
    for (size_t i = 0; i < order.size(); ++i) {
        if (i) output += L",";
        output += std::to_wstring(order[i]+1);
        changed |= i != order[i];
    }
    ETG_LOG(L"ETG order: group=%llu anchor=%u proposed old indices=[%s] changed=%d",
            static_cast<unsigned long long>(group),unsigned(anchorIndex+1),output.c_str(),int(changed));
    return {group, addedIndex, std::move(order), changed};
}

void CaptureNativeOrder(HeaderRecord& record, c::TabView const& tab, Inspectable const& dragged) {
    record.nativeDragBefore.clear();
    record.nativeDragMemberships.clear();
    record.nativeDragAccepted = false;
    record.nativeDragLeftWindow = false;
    record.nativeDragChanges = 0;
    record.nativeOrderProbe = false;
    record.nativeOrderProbeReady = false;
    record.nativeDraggedItem = dragged ? winrt::make_weak(dragged) : winrt::weak_ref<Inspectable>{};
    // Explicit native interaction supersedes any still-queued programmatic move.
    record.pendingOrderGroup = 0;
    record.pendingOrderAnchor = winrt::weak_ref<Inspectable>{};
    record.pendingOrderAdded = winrt::weak_ref<Inspectable>{};
    record.pendingBlockGroup = 0;
    record.pendingBlockBefore.clear();
    VisitNativeItems(tab,[&](Inspectable const& item) {
        record.nativeDragBefore.push_back(winrt::make_weak(item));
        uint64_t groupId = 0;
        for (auto const& group : record.groups) if (HasMember(group,item)) {
            groupId=group.id;break;
        }
        record.nativeDragMemberships.push_back(groupId);
    });
    // Do not freeze visual refresh if capture itself failed.
    record.nativeOrderProbe = true;
    ETG_LOG(L"ETG order: drag before count=%u",unsigned(record.nativeDragBefore.size()));
}

// Observe the committed native reorder, never intercept the native tab drag.
// Check the identities and memberships captured at drag start before touching
// our own model; transfers to another window, a cancel, or concurrent changes
// cannot accidentally assign a different tab.
void ApplyNativeDragMembership(HeaderRecord& record, std::vector<NativeVisual>& visuals) {
    if (!record.nativeOrderProbeReady || !record.nativeDragAccepted || record.nativeDragLeftWindow) return;
    auto dragged = record.nativeDraggedItem.get();
    if (!dragged || visuals.size() != record.nativeDragBefore.size() ||
        record.nativeDragMemberships.size() != visuals.size()) return;
    std::vector<size_t> order;
    size_t oldDragged = visuals.size(), newDragged = visuals.size();
    for (size_t i=0;i<visuals.size();++i) {
        size_t old=visuals.size();
        for (size_t j=0;j<record.nativeDragBefore.size();++j)
            if (record.nativeDragBefore[j].get() == visuals[i].item) {old=j;break;}
        if (old==visuals.size() ||
            std::find(order.begin(),order.end(),old)!=order.end() ||
            visuals[i].groupId != record.nativeDragMemberships[old]) {
            ETG_LOG(L"ETG drag: source identities or memberships changed; ignored");
            return;
        }
        order.push_back(old);
        if (visuals[i].item == dragged) {oldDragged=old;newDragged=i;}
    }
    if (newDragged == visuals.size()) return;
    auto decision=PlanNativeTabDrop(record.nativeDragMemberships,order,oldDragged);
    if (!decision.valid) {
        ETG_LOG(L"ETG drag: no verified single-item position change; membership retained");
        return;
    }
    auto oldGroup = visuals[newDragged].groupId;
    if (decision.group != oldGroup) {
        if (decision.group) {
            // Explorer placed the item next to the crossed group already:
            // do not invoke the context-action append/reorder path.
            if (!Assign(record,decision.group,dragged,false)) return;
        } else Unassign(record,dragged);
        visuals[newDragged].groupId=decision.group;
    }
    ETG_LOG(L"ETG drag: from=%u to=%u old-group=%llu new-group=%llu changed=%d",
        unsigned(oldDragged+1),unsigned(newDragged+1),
        static_cast<unsigned long long>(oldGroup),static_cast<unsigned long long>(decision.group),
        int(oldGroup != decision.group));
}

void LogNativeOrderAfter(HeaderRecord& record, std::vector<NativeVisual> const& visuals) {
    if (!record.nativeOrderProbeReady) return;
    record.nativeOrderProbeReady = false;
    std::wstring sourceOrder, spatialOrder;
    std::vector<std::pair<double,size_t>> spatial;
    auto host = record.inlineHost.get();
    auto list = record.inlineList.get();
    bool allFound = visuals.size() == record.nativeDragBefore.size();
    for (size_t i=0;i<visuals.size();++i) {
        size_t old = record.nativeDragBefore.size();
        for (size_t j=0;j<record.nativeDragBefore.size();++j)
            if (record.nativeDragBefore[j].get() == visuals[i].item) { old=j;break; }
        if (i) sourceOrder += L",";
        if (old == record.nativeDragBefore.size()) { sourceOrder += L"?"; allFound=false; }
        else sourceOrder += std::to_wstring(old+1);
        auto container = visuals[i].container;
        if (host && list && container && container.Visibility() == x::Visibility::Visible &&
            container.ActualWidth() > 0 && old < record.nativeDragBefore.size()) {
            auto p = container.TransformToVisual(host).TransformPoint({0,0});
            spatial.push_back({p.X,old+1});
        }
    }
    std::sort(spatial.begin(),spatial.end());
    for (auto const& pair : spatial) {
        if (!spatialOrder.empty()) spatialOrder += L",";
        spatialOrder += std::to_wstring(pair.second);
    }
    ETG_LOG(L"ETG order: drag after source=[%s] visible X=[%s] preserved=%d item-events=%u",
        sourceOrder.c_str(),spatialOrder.c_str(),int(allFound),record.nativeDragChanges);
    record.nativeDragBefore.clear();
    record.nativeDragMemberships.clear();
    record.nativeDraggedItem = winrt::weak_ref<Inspectable>{};
    record.nativeDragAccepted = false;
}

bool OwnsHidden(HeaderRecord& record, NativeVisual const& v) {
    for (auto const& hidden : record.hidden)
        if (hidden.item.get() == v.item && hidden.container.get() == v.container) return true;
    return false;
}

bool CanHide(HeaderRecord& record, NativeVisual const& v) {
    // An unrealized tab will be revisited when its visual is created.
    if (!v.container) return true;
    if (OwnsHidden(record, v) && v.container.Visibility() == x::Visibility::Collapsed) return true;
    // Do not overwrite Explorer's binding or another local visibility value.
    return v.container.Visibility() == x::Visibility::Visible &&
        v.container.ReadLocalValue(x::UIElement::VisibilityProperty()) == x::DependencyProperty::UnsetValue();
}

void RevealHidden(HiddenTab const& entry) {
    if (auto container = entry.container.get())
        if (container.Visibility() == x::Visibility::Collapsed)
            container.ClearValue(x::UIElement::VisibilityProperty());
}

void RemoveInlineHost(HeaderRecord& record) noexcept;

void ClearOwnedTabVisuals(HeaderRecord& record) noexcept {
    for (auto const& entry : record.hidden) {
        try { RevealHidden(entry); } catch (...) {}
    }
    record.hidden.clear();
    for (auto const& accent : record.accents) {
        try {
            auto root = accent.root.get();
            auto marker = accent.marker.get();
            if (root && marker) {
                uint32_t index = 0;
                if (root.Children().IndexOf(marker, index)) root.Children().RemoveAt(index);
            }
        } catch (...) {}
    }
    record.accents.clear();
    record.chipSignature.clear();
}

void ClearVisuals(HeaderRecord& record) noexcept {
    RemoveInlineHost(record);
    ClearOwnedTabVisuals(record);
}

bool GroupHidden(HeaderRecord& record, uint64_t id) {
    auto group = FindGroup(record, id);
    return group && group->collapsed;
}

// Keep the native selected tab visible; never create/close a tab to collapse.
void ToggleGroup(std::shared_ptr<HeaderRecord> const& record, uint64_t id) {
    if (!GroupsActive()) return;
    auto tab = record->tab.get();
    if (!tab) return;
    PruneGroups(*record, tab);
    auto group = FindGroup(*record, id);
    if (!group) return;
    if (group->collapsed) {
        group->collapsed = false;
        ScheduleVisualRefresh(record);
        return;
    }
    auto visuals = SnapshotTabs(*record, tab);
    if (group->members.empty() || visuals.empty()) return;
    auto selected = tab.SelectedItem();
    Inspectable alternative{nullptr};
    bool foundMember = false;
    for (auto const& v : visuals) {
        if (v.groupId == id) {
            foundMember = true;
            if (!CanHide(*record, v)) {
                ETG_LOG(L"ETG visual: native visibility owned externally; collapse skipped");
                return;
            }
        } else if (!GroupHidden(*record, v.groupId) && v.container &&
                   v.container.Visibility() == x::Visibility::Visible && !alternative) {
            alternative = v.item;
        }
    }
    if (!foundMember || !alternative) {
        ETG_LOG(L"ETG visual: collapse declined; keep one visible native tab");
        return;
    }
    if (HasMember(*group, selected)) {
        tab.SelectedItem(alternative);
        if (tab.SelectedItem() != alternative) {
            ETG_LOG(L"ETG visual: native selection did not change; collapse skipped");
            return;
        }
    }
    group = FindGroup(*record, id);
    if (!group) return;
    group->collapsed = true;
    ScheduleVisualRefresh(record);
}

c::Grid FindTabLayout(c::TabViewItem const& tab) {
    // UWPSpy confirmed the direct template grid is called LayoutRoot.
    const auto count = x::Media::VisualTreeHelper::GetChildrenCount(tab);
    for (int i = 0; i < count; ++i) {
        auto grid = x::Media::VisualTreeHelper::GetChild(tab, i).try_as<c::Grid>();
        if (grid && grid.Name() == L"LayoutRoot") return grid;
    }
    return nullptr;
}

void RefreshAccents(HeaderRecord& record, std::vector<NativeVisual> const& visuals) {
    // Delete only our own overlay. Never restyle Explorer's native templates.
    auto& accents = record.accents;
    for (auto i = accents.begin(); i != accents.end();) {
        auto container = i->container.get();
        auto root = i->root.get();
        auto marker = i->marker.get();
        bool keep = false;
        if (container && root && marker) {
            for (auto const& v : visuals) if (v.container == container) {
                auto group = FindGroup(record, v.groupId);
                keep = group && group->color == i->color && FindTabLayout(container) == root;
                break;
            }
            uint32_t index = 0;
            if (!root.Children().IndexOf(marker, index)) keep = false;
            else if (!keep) root.Children().RemoveAt(index);
        }
        if (keep) ++i; else i = accents.erase(i);
    }
    for (auto const& v : visuals) {
        auto group = FindGroup(record, v.groupId);
        if (!v.container || !group || !group->id) continue;
        bool exists = false;
        for (auto const& a : accents) if (a.container.get() == v.container) { exists = true; break; }
        if (exists) continue;
        auto root = FindTabLayout(v.container);
        if (!root) continue;
        auto const& rgb = kColors[group->color % ARRAYSIZE(kColors)];
        c::Border marker;
        marker.Background(x::Media::SolidColorBrush(winrt::Windows::UI::Color{255,rgb.r,rgb.g,rgb.b}));
        marker.Height(3);
        marker.Margin(x::Thickness{8,0,8,1});
        marker.VerticalAlignment(x::VerticalAlignment::Bottom);
        marker.HorizontalAlignment(x::HorizontalAlignment::Stretch);
        marker.IsHitTestVisible(false);
        c::Grid::SetColumnSpan(marker, static_cast<int32_t>((std::max)(1u, root.ColumnDefinitions().Size())));
        c::Grid::SetRowSpan(marker, static_cast<int32_t>((std::max)(1u, root.RowDefinitions().Size())));
        accents.push_back({winrt::make_weak(root), winrt::make_weak(marker),
                           winrt::make_weak(v.container), group->color});
        try { root.Children().Append(marker); }
        catch (...) { accents.pop_back(); throw; }
    }
}

// Pointer capture belongs only to our dedicated group grip. Native Explorer
// tab dragging and normal group chip clicks continue to own their own gestures.
void ResetGroupDrag(HeaderRecord& record) noexcept {
    c::Border grip{nullptr};
    try { grip = record.dragGrip.get(); } catch (...) {}
    record.dragGroup = 0;
    record.dragPointer = 0;
    record.dragGrip = winrt::weak_ref<c::Border>{};
    if (grip) try { grip.ReleasePointerCaptures(); } catch (...) {}
    for (auto const& visual : record.chipVisuals)
        try { if (auto b = visual.button.get()) b.Opacity(1.0); } catch (...) {}
}

struct GroupDrop {
    bool valid = false;
    size_t boundary = 0;
};

struct GroupDropSpan {
    size_t first,last;
    uint64_t group;
    double left=0,right=0;
    bool measured=false;
};

// Resolve target boundaries using the actual native items and real inline
// chip geometry. A collapsed group is represented by its chip. Every
// nonempty group is treated as one block, never a target in its interior.
GroupDrop GetGroupDrop(HeaderRecord& record, std::vector<NativeVisual> const& visuals,
                       x::Input::PointerRoutedEventArgs const& args) {
    auto host=record.inlineHost.get();
    auto list=record.inlineList.get();
    auto canvas=record.inlineCanvas.get();
    if (host && list && canvas) {
        auto p=args.GetCurrentPoint(host).Position();
        auto origin=list.TransformToVisual(host).TransformPoint({0,0});
        double leftLimit=origin.X,rightLimit=origin.X+list.ActualWidth();
        if (p.X >= leftLimit-2 && p.X <= rightLimit+2 && p.Y >= origin.Y-3 &&
            p.Y <= origin.Y+list.ActualHeight()+3) {
            std::vector<GroupDropSpan> spans;
            for(size_t i=0;i<visuals.size();) {
                size_t end=i;
                auto group=visuals[i].groupId;
                if(group) while(end+1<visuals.size() && visuals[end+1].groupId==group) ++end;
                GroupDropSpan span{i,end,group};
                auto include=[&](x::FrameworkElement const& element) {
                    if (!element || element.Visibility()!=x::Visibility::Visible ||
                        element.ActualWidth() <= 0) return;
                    auto x0=element.TransformToVisual(host).TransformPoint({0,0}).X;
                    double l=(std::max)(leftLimit,double(x0));
                    double r=(std::min)(rightLimit,double(x0)+element.ActualWidth());
                    if(r<=l) return;
                    if(!span.measured) {span.left=l;span.right=r;span.measured=true;}
                    else {span.left=(std::min)(span.left,l);span.right=(std::max)(span.right,r);}
                };
                for(size_t j=i;j<=end;++j) if(visuals[j].container) include(visuals[j].container);
                if(group) for(auto const& chip : record.chipVisuals) if(chip.id==group) {
                    auto button=chip.button.get();
                    if(button && x::Media::VisualTreeHelper::GetParent(button) == canvas.as<x::DependencyObject>())
                        include(button);
                }
                if(span.measured) spans.push_back(span);
                i=end+1;
            }
            double nearest=24.0;
            GroupDrop result{};
            for(auto const& span : spans) {
                if(p.X>=span.left && p.X<=span.right) {
                    if(span.group==record.dragGroup) return {};
                    return {true,p.X < (span.left+span.right)/2 ? span.first : span.last+1};
                }
                if(span.group==record.dragGroup) continue;
                auto distance=p.X<span.left ? span.left-p.X : p.X-span.right;
                if(distance<nearest) {
                    nearest=distance;
                    result={true,p.X<span.left ? span.first : span.last+1};
                }
            }
            if(result.valid) return result;
        }
    }
    // If a native anchor was unavailable, a fallback chip can still target
    // the real first/last member of another group.
    auto chips=record.chips.get();
    auto scroll=record.chipScroll.get();
    if(!chips || !scroll || scroll.Visibility()!=x::Visibility::Visible) return {};
    auto viewport=args.GetCurrentPoint(scroll).Position();
    if(viewport.X<0 || viewport.Y<0 || viewport.X>scroll.ActualWidth() ||
        viewport.Y>scroll.ActualHeight()) return {};
    auto point=args.GetCurrentPoint(chips).Position();
    for(auto const& v:record.chipVisuals) {
        if(v.id==record.dragGroup) continue;
        auto button=v.button.get();
        if(!button || button.ActualWidth()<=0 ||
           x::Media::VisualTreeHelper::GetParent(button)!=chips.as<x::DependencyObject>()) continue;
        auto left=button.TransformToVisual(chips).TransformPoint({0,0}).X;
        if(point.X<left || point.X>left+button.ActualWidth()) continue;
        size_t first=visuals.size(),last=visuals.size();
        for(size_t i=0;i<visuals.size();++i) if(visuals[i].groupId==v.id) {
            if(first==visuals.size()) first=i;
            last=i;
        }
        if(first==visuals.size()) return {};
        return {true,point.X < left+button.ActualWidth()/2 ? first : last+1};
    }
    return {};
}

void ConnectGroupGrip(std::shared_ptr<HeaderRecord> const& record, c::Border const& grip,
                      uint64_t id) {
    std::weak_ptr<HeaderRecord> weak=record;
    c::ToolTipService::SetToolTip(grip,winrt::box_value(winrt::hstring(L"Drag to move all tabs in this group")));
    grip.PointerPressed([weak,id](Inspectable const& sender,x::Input::PointerRoutedEventArgs const& args) {
        try {
            auto state=weak.lock();
            if(!GroupsActive() || !state || state->dragGroup || state->nativeAutoBusy ||
               state->groupBatchBusy || state->nativeOrderProbe || state->nativeOrderProbeReady || state->nativeAutoDisabled) return;
            auto group=FindGroup(*state,id);
            auto tab=state->tab.get();
            auto g=sender.as<c::Border>();
            if(!group || group->members.empty() || !tab ||
               !args.GetCurrentPoint(g).Properties().IsLeftButtonPressed()) return;
            args.Handled(true);
            if(!g.CapturePointer(args.Pointer())) return;
            state->dragGroup=id;
            state->dragPointer=args.Pointer().PointerId();
            state->dragGrip=winrt::make_weak(g);
            state->dragStartX=args.GetCurrentPoint(tab).Position().X;
        } catch(...) {if(auto state=weak.lock()) ResetGroupDrag(*state);}
    });
    grip.PointerMoved([weak,id](Inspectable const&,x::Input::PointerRoutedEventArgs const& args) {
        try {
            auto state=weak.lock();
            if(!GroupsActive() || !state || state->dragGroup!=id ||
               state->dragPointer!=args.Pointer().PointerId()) return;
            args.Handled(true);
            auto tab=state->tab.get();
            if(!tab) return;
            bool dragging=std::abs(args.GetCurrentPoint(tab).Position().X-state->dragStartX)>=6;
            for(auto const& v:state->chipVisuals) if(v.id==id)
                if(auto button=v.button.get()) button.Opacity(dragging?0.55:1.0);
        } catch(...) {}
    });
    grip.PointerReleased([weak,id](Inspectable const&,x::Input::PointerRoutedEventArgs const& args) {
        try {
            auto state=weak.lock();
            if(!state || state->dragGroup!=id || state->dragPointer!=args.Pointer().PointerId()) return;
            args.Handled(true);
            auto tab=state->tab.get();
            if(GroupsActive() && tab && std::abs(args.GetCurrentPoint(tab).Position().X-state->dragStartX)>=6) {
                auto visuals=SnapshotTabs(*state,tab);
                auto drop=GetGroupDrop(*state,visuals,args);
                if(drop.valid) {
                    std::vector<winrt::weak_ref<Inspectable>> before;
                    for(auto const& v:visuals) before.push_back(winrt::make_weak(v.item));
                    state->pendingBlockBefore=std::move(before);
                    state->pendingBlockBoundary=drop.boundary;
                    state->pendingBlockGroup=id;
                    ETG_LOG(L"ETG block: requested group=%llu boundary=%u",
                        static_cast<unsigned long long>(id),unsigned(drop.boundary));
                }
            }
            ResetGroupDrag(*state);
            ScheduleVisualRefresh(state);
        } catch(...) {
            if(auto state=weak.lock()) {ResetGroupDrag(*state);ScheduleVisualRefresh(state);}
        }
    });
    auto cancel=[weak,id](Inspectable const&,x::Input::PointerRoutedEventArgs const& args) {
        try {
            if(auto state=weak.lock()) if(state->dragGroup==id &&
                state->dragPointer==args.Pointer().PointerId()) {
                ResetGroupDrag(*state);
                ScheduleVisualRefresh(state);
            }
        } catch(...) {}
    };
    grip.PointerCanceled(cancel);
    grip.PointerCaptureLost(cancel);
}

// Group headers are our own buttons on a transparent overlay, not fake
// TabViewItems. Only reserve space using the tested native tab Margin.
bool SameMargin(x::Thickness const& a, x::Thickness const& b) {
    return a.Left == b.Left && a.Top == b.Top && a.Right == b.Right && a.Bottom == b.Bottom;
}

void RestoreInlineMargins(HeaderRecord& record) noexcept {
    for (auto const& entry : record.inlineMargins) try {
        if (auto tab = entry.tab.get())
            if (SameMargin(tab.Margin(), entry.applied))
                tab.ClearValue(x::FrameworkElement::MarginProperty());
    } catch (...) {}
    record.inlineMargins.clear();
}

// MaxWidth is a layout cap; Explorer still owns Width and computes it
// normally. Release only the exact local value installed by this mod.
bool OwnsInlineWidth(OwnedTabWidth const& entry, c::TabViewItem const& tab) {
    auto property = x::FrameworkElement::MaxWidthProperty();
    return tab && entry.tab.get() == tab && !tab.GetBindingExpression(property) &&
        tab.ReadLocalValue(property) != x::DependencyProperty::UnsetValue() &&
        tab.MaxWidth() == entry.applied;
}

void RestoreInlineWidths(HeaderRecord& record) noexcept {
    for (auto const& entry : record.inlineWidths) try {
        if (auto tab = entry.tab.get())
            if (OwnsInlineWidth(entry,tab))
                tab.ClearValue(x::FrameworkElement::MaxWidthProperty());
    } catch (...) {}
    record.inlineWidths.clear();
}

bool IsNumericLocal(Inspectable const& local, double current) {
    return local && local != x::DependencyProperty::UnsetValue() &&
        winrt::unbox_value_or<double>(local,NAN) == current;
}

bool OwnsColumnLimit(OwnedColumnLimit const& entry, c::ColumnDefinition const& column) {
    return column && entry.column.get() == column && column.MaxWidth() == entry.applied &&
        IsNumericLocal(column.ReadLocalValue(c::ColumnDefinition::MaxWidthProperty()),entry.applied);
}

void RestoreColumnLimit(HeaderRecord& record) noexcept {
    try {
        auto& entry = record.columnLimit;
        auto column = entry.column.get();
        if (OwnsColumnLimit(entry,column)) {
            auto property = c::ColumnDefinition::MaxWidthProperty();
            if (entry.previous == x::DependencyProperty::UnsetValue()) column.ClearValue(property);
            else if (entry.previous) column.SetValue(property,entry.previous);
        }
    } catch (...) {}
    record.columnLimit = {};
}

bool OwnsListLimit(OwnedListLimit const& entry, x::FrameworkElement const& list) {
    auto property = x::FrameworkElement::MaxWidthProperty();
    return list && entry.list.get() == list && list.MaxWidth() == entry.applied &&
        !list.GetBindingExpression(property) && IsNumericLocal(list.ReadLocalValue(property),entry.applied);
}

void RestoreListLimit(HeaderRecord& record) noexcept {
    try {
        auto list = record.listLimit.list.get();
        if (OwnsListLimit(record.listLimit,list))
            list.ClearValue(x::FrameworkElement::MaxWidthProperty());
    } catch (...) {}
    record.listLimit = {};
}

void RestoreViewportLimits(HeaderRecord& record) noexcept {
    RestoreListLimit(record);
    RestoreColumnLimit(record);
    record.safeViewportWidth = 0;
}

void HideInlineNavigation(HeaderRecord& record) noexcept {
    try {
        if (auto back = record.scrollBack.get()) back.Visibility(x::Visibility::Collapsed);
        if (auto next = record.scrollForward.get()) next.Visibility(x::Visibility::Collapsed);
    } catch (...) {}
    record.scrollOverflow = false;
}

// The removal/insertion callbacks can recalculate native tab widths. Leave
// the header/overlay parented and its fallback scroll in its current state
// during that operation; moving the chips back to the left would temporarily
// change the native space available for tabs. Only release owned per-tab
// properties that could otherwise survive native container recycling.
void PrepareForNativeMove(HeaderRecord& record) noexcept {
    const bool wasBusy = record.inlineBusy;
    record.inlineBusy = true;
    RestoreInlineWidths(record);
    RestoreInlineMargins(record);
    record.inlineSlots.clear();
    try {
        if (auto canvas = record.inlineCanvas.get())
            for (auto const& child : canvas.Children()) child.Visibility(x::Visibility::Collapsed);
    } catch (...) {}
    ClearOwnedTabVisuals(record);
    record.inlineBusy = wasBusy;
}

void ResetInlinePlacement(HeaderRecord& record) noexcept {
    const bool wasBusy = record.inlineBusy;
    record.inlineBusy = true;
    RestoreInlineWidths(record);
    RestoreInlineMargins(record);
    try {
        auto canvas = record.inlineCanvas.get();
        auto chips = record.chips.get();
        auto scroll = record.chipScroll.get();
        std::vector<c::Button> retained;
        for (auto const& visual : record.chipVisuals)
            if (auto chip = visual.button.get()) retained.push_back(chip);
        if (canvas) canvas.Children().Clear();
        // Reparent in the original model order, retaining the working fallback.
        if (chips) {
            chips.Children().Clear();
            for (auto const& visual : record.chipVisuals) if (auto chip = visual.button.get()) {
                chip.ClearValue(x::FrameworkElement::WidthProperty());
                chip.Visibility(x::Visibility::Visible);
                if (auto grip = visual.grip.get()) grip.Visibility(x::Visibility::Visible);
                chips.Children().Append(chip);
            }
        }
        if (scroll) scroll.Visibility(record.groups.empty() ? x::Visibility::Collapsed : x::Visibility::Visible);
    } catch (...) {}
    record.inlineSlots.clear();
    record.inlineBusy = wasBusy;
}

void RemoveInlineHost(HeaderRecord& record) noexcept {
    ResetInlinePlacement(record);
    RestoreViewportLimits(record);
    record.viewportUnavailable = false;
    record.viewportTemplateLogged = false;
    try {
        auto tab = record.tab.get();
        if (tab && record.inlineLayoutRegistered) tab.LayoutUpdated(record.inlineLayoutToken);
    } catch (...) {}
    record.inlineLayoutRegistered = false;
    try {
        if (auto scroll = record.inlineScroll.get())
            if (record.scrollViewRegistered) scroll.ViewChanged(record.scrollViewToken);
    } catch (...) {}
    record.scrollViewRegistered = false;
    record.scrollViewUnavailable = false;
    record.inlineWidthUnavailable = false;
    record.offscreenHeaders = 0;
    record.inlineScroll = winrt::weak_ref<c::ScrollViewer>{};
    HideInlineNavigation(record);
    try {
        auto host = record.inlineHost.get();
        auto canvas = record.inlineCanvas.get();
        if (host && canvas) {
            uint32_t index = 0;
            if (host.Children().IndexOf(canvas,index)) host.Children().RemoveAt(index);
        }
    } catch (...) {}
    record.inlineCanvas = winrt::weak_ref<c::Canvas>{};
    record.inlineHost = winrt::weak_ref<c::Grid>{};
    record.inlineList = winrt::weak_ref<x::FrameworkElement>{};
}

x::FrameworkElement FindNamedVisual(x::DependencyObject const& parent, wchar_t const* name, int depth) {
    if (!parent || depth < 0) return nullptr;
    if (auto fe = parent.try_as<x::FrameworkElement>())
        if (fe.Name() == name) return fe;
    // These two named elements are in Explorer's TabView template, not the content.
    const auto count = x::Media::VisualTreeHelper::GetChildrenCount(parent);
    for (int i = 0; i < count; ++i) {
        auto child = x::Media::VisualTreeHelper::GetChild(parent,i);
        if (child.try_as<c::TabViewItem>()) continue;
        if (auto found = FindNamedVisual(child,name,depth-1)) return found;
    }
    return nullptr;
}

// Coordinates and widths are in XAML DIPs, not physical screen pixels.
constexpr double kCaptionGutter = 156.0;

double PlanSafeViewport(double rootWidth, double listLeft, double addWidth,
                        double nativeCapacity, double captionGutter) {
    if (!std::isfinite(rootWidth) || !std::isfinite(listLeft) || !std::isfinite(addWidth) ||
        std::isnan(nativeCapacity) || !std::isfinite(captionGutter) ||
        rootWidth <= 0 || listLeft < 0 || addWidth <= 0 || nativeCapacity <= 0 ||
        captionGutter < 0 || listLeft >= rootWidth) return 0;
    // The right edge of the native + column must be before the caption
    // gutter. The viewport may be tiny in a narrow window, but never grows
    // to accommodate excess tabs: the native ScrollViewer handles those.
    return (std::max)(1.0,std::floor((std::min)(nativeCapacity,
        rootWidth-listLeft-addWidth-captionGutter)));
}

void RefreshViewportLimit(HeaderRecord& record) noexcept {
    if (record.inlineBusy || record.inlineUnavailable || record.viewportUnavailable ||
        record.nativeAutoBusy || record.groupBatchBusy || record.nativeOrderProbe || record.dragGroup) return;
    try {
        auto host = record.inlineHost.get();
        auto list = record.inlineList.get();
        auto tab = record.tab.get();
        if (!host || !list || !tab || record.groups.empty()) {
            RestoreViewportLimits(record);
            return;
        }
        // This template is the one already discovered by the inline code.
        // Check that the list and real add button occupy adjacent grid columns.
        auto columns = host.ColumnDefinitions();
        auto index = c::Grid::GetColumn(list);
        if (index < 0 || static_cast<uint32_t>(index+1) >= columns.Size() ||
            c::Grid::GetColumnSpan(list) != 1 ||
            x::Media::VisualTreeHelper::GetParent(list) != host.as<x::DependencyObject>()) {
            RestoreViewportLimits(record);
            return;
        }
        auto add = FindNamedVisual(host,L"AddButton",8);
        if (!add || add.Visibility() != x::Visibility::Visible) {
            if (!add && !record.viewportTemplateLogged) {
                record.viewportTemplateLogged = true;
                ETG_LOG(L"ETG viewport: native AddButton not found; retaining previous layout");
            }
            RestoreViewportLimits(record);
            return;
        }
        auto branch = add.as<x::DependencyObject>();
        for (int i=0;i<5 && branch;++i) {
            auto parent = x::Media::VisualTreeHelper::GetParent(branch);
            if (parent == host.as<x::DependencyObject>()) break;
            branch = parent;
        }
        auto addColumn = branch.try_as<x::FrameworkElement>();
        if (!addColumn || x::Media::VisualTreeHelper::GetParent(addColumn) != host.as<x::DependencyObject>() ||
            c::Grid::GetColumn(addColumn) != index+1) {
            RestoreViewportLimits(record);
            return;
        }
        auto root = list.XamlRoot();
        if (!root || !root.Content() || root.Size().Width <= 0) return;
        const double rootWidth = root.Size().Width;
        const double listLeft = list.TransformToVisual(root.Content()).TransformPoint({0,0}).X;
        const double addWidth = columns.GetAt(static_cast<uint32_t>(index+1)).ActualWidth();
        if (addWidth <= 0 || listLeft < 0) return; // unsettled layout
        auto column = columns.GetAt(static_cast<uint32_t>(index));
        auto& entry = record.columnLimit;
        if (auto old = entry.column.get()) if (old != column) RestoreColumnLimit(record);
        // Native TabView can recompute its column limit on resize/item
        // changes. If it overwrote our exact value, adopt the fresh native
        // numeric value as baseline, never restore a stale one.
        bool ownColumn = OwnsColumnLimit(entry,column);
        if (!ownColumn) entry = {};
        const auto nativeMax = ownColumn ? entry.nativeMax : column.MaxWidth();
        if (std::isnan(nativeMax) || nativeMax <= 0) {
            RestoreViewportLimits(record);
            return;
        }
        const auto cap = PlanSafeViewport(rootWidth,listLeft,addWidth,nativeMax,kCaptionGutter);
        if (cap <= 0) return;
        const bool changed = std::abs(record.safeViewportWidth-cap) >= 1;
        record.safeViewportWidth = cap;
        // The native grid's numeric MaxWidth is what keeps its add button
        // next to the actual tab viewport, even for a pixel-sized column.
        // Never replace a binding or a non-numeric local value.
        auto columnProperty = c::ColumnDefinition::MaxWidthProperty();
        if (cap < nativeMax-0.5 && column.MinWidth() <= cap) {
            if (!ownColumn) {
                auto local = column.ReadLocalValue(columnProperty);
                if (local == x::DependencyProperty::UnsetValue() || IsNumericLocal(local,nativeMax)) {
                    entry = {winrt::make_weak(column),local,nativeMax,cap};
                    column.MaxWidth(cap);
                }
            } else if (entry.applied != cap) {
                entry.applied = cap;
                column.MaxWidth(cap);
            }
        } else if (ownColumn) {
            RestoreColumnLimit(record);
        }
        // Also bound the measured ListView itself. This is a second
        // independent guard for Auto columns and is only installed over
        // an unset/unbound local property (the native scroll modes remain).
        auto& item = record.listLimit;
        if (auto old = item.list.get()) if (old != list) RestoreListLimit(record);
        auto property = x::FrameworkElement::MaxWidthProperty();
        const bool ownList = OwnsListLimit(item,list);
        if (!ownList) item = {};
        const auto original = ownList ? item.original : list.MaxWidth();
        if (original > cap+0.5 && list.MinWidth() <= cap) {
            if (!ownList) {
                if (list.ReadLocalValue(property) == x::DependencyProperty::UnsetValue() &&
                    !list.GetBindingExpression(property)) {
                    item = {winrt::make_weak(list),original,cap};
                    list.MaxWidth(cap);
                }
            } else if (item.applied != cap) {
                item.applied = cap;
                list.MaxWidth(cap);
            }
        } else if (ownList) {
            RestoreListLimit(record);
        }
        if (changed)
            ETG_LOG(L"ETG viewport: root=%.1f left=%.1f add=%.1f native=%.1f safe=%.1f column=%d list=%d",
                rootWidth,listLeft,addWidth,nativeMax,cap,
                int(OwnsColumnLimit(entry,column)),int(OwnsListLimit(item,list)));
    } catch (...) {
        RestoreViewportLimits(record);
        record.viewportUnavailable = true;
        ETG_LOG(L"ETG viewport: limit unavailable 0x%08X",unsigned(winrt::to_hresult()));
    }
}

// Work from the native TabColumn's maximum budget, not its current
// Auto-sized ActualWidth: using the latter would repeatedly shrink the tabs.
// Width() is Explorer's requested equal width, independent of our MaxWidth.
double PlanInlineWidthCap(double budget, double margins, size_t visibleCount) {
    if (!std::isfinite(budget) || !std::isfinite(margins) || budget <= 0 ||
        margins < 0 || !visibleCount) return 0;
    // Keep names reasonably readable; anything wider than the viewport
    // at this floor is handled by native horizontal scrolling.
    return (std::max)(96.0,std::floor((budget-margins)/double(visibleCount)));
}

void RefreshInlineWidths(HeaderRecord& record) noexcept {
    if (record.inlineBusy || record.inlineUnavailable || record.inlineWidthUnavailable ||
        record.nativeAutoBusy || record.groupBatchBusy || record.nativeOrderProbe || record.dragGroup) return;
    try {
        auto tab = record.tab.get();
        auto host = record.inlineHost.get();
        auto list = record.inlineList.get();
        if (!tab || !host || !list || record.inlineSlots.empty() ||
            tab.TabWidthMode() != c::TabViewWidthMode::Equal) {
            RestoreInlineWidths(record);
            return;
        }
        auto columns = host.ColumnDefinitions();
        auto index = c::Grid::GetColumn(list);
        if (index < 0 || static_cast<uint32_t>(index) >= columns.Size() ||
            c::Grid::GetColumnSpan(list) != 1) {
            RestoreInlineWidths(record);
            return;
        }
        auto capacity = columns.GetAt(static_cast<uint32_t>(index)).MaxWidth();
        if (record.safeViewportWidth > 0) capacity = (std::min)(capacity,record.safeViewportWidth);
        // Require a real finite budget from Explorer's native layout.
        if (!std::isfinite(capacity) || capacity <= 0 || tab.ActualWidth() <= 0 ||
            capacity > tab.ActualWidth()+24) {
            RestoreInlineWidths(record);
            return;
        }
        auto padding = tab.Padding();
        double budget = capacity - 24 - padding.Left - padding.Right;
        if (auto scroll = record.inlineScroll.get())
            if (scroll.ActualWidth() > 0)
                budget -= (std::max)(0.0,list.ActualWidth()-scroll.ActualWidth());
        auto visuals = SnapshotTabs(record,tab);
        std::vector<c::TabViewItem> visible;
        size_t visibleCount = 0;
        double margins = 0;
        for (auto const& v : visuals) {
            if (!v.container) {
                // Count potentially visible, unrealized items as well.
                if (!GroupHidden(record,v.groupId)) ++visibleCount;
                continue;
            }
            if (v.container.Visibility() != x::Visibility::Visible) continue;
            ++visibleCount;
            visible.push_back(v.container);
            auto margin = v.container.Margin();
            margins += margin.Left+margin.Right;
        }
        auto cap = PlanInlineWidthCap(budget,margins,visibleCount);
        // Reconcile existing ownership. No native Width, MinWidth, binding,
        // item model, or scroll setting is changed by this layout pass.
        auto property = x::FrameworkElement::MaxWidthProperty();
        auto needed = [&](c::TabViewItem const& item, double original) {
            return cap > 0 && std::isfinite(item.Width()) &&
                item.Width() > cap+0.5 && original > cap+0.5 &&
                item.MinWidth() <= cap;
        };
        bool changed = false;
        auto& widths = record.inlineWidths;
        for (auto it = widths.begin(); it != widths.end();) {
            auto item = it->tab.get();
            const bool owned = OwnsInlineWidth(*it,item);
            if (!owned || std::find(visible.begin(),visible.end(),item) == visible.end() ||
                !needed(item,it->original)) {
                if (owned) item.ClearValue(property);
                it = widths.erase(it);
                changed = true;
                continue;
            }
            if (it->applied != cap) {
                // Record the new value before the setter for cleanup on error.
                it->applied = cap;
                item.MaxWidth(cap);
                changed = true;
            }
            ++it;
        }
        for (auto const& item : visible) {
            if (item.ReadLocalValue(property) != x::DependencyProperty::UnsetValue() ||
                item.GetBindingExpression(property)) continue;
            auto original = item.MaxWidth();
            if (!needed(item,original)) continue;
            widths.push_back({winrt::make_weak(item),original,cap});
            item.MaxWidth(cap);
            changed = true;
        }
        if (changed)
            ETG_LOG(L"ETG overflow: tab-budget=%.1f margins=%.1f visible=%u cap=%.1f capped=%u",
                budget,margins,unsigned(visibleCount),cap,unsigned(widths.size()));
    } catch (...) {
        RestoreInlineWidths(record);
        record.inlineWidthUnavailable = true;
        ETG_LOG(L"ETG overflow: adaptive width unavailable 0x%08X",unsigned(winrt::to_hresult()));
    }
}

void UpdateInlineNavigation(HeaderRecord& record) noexcept {
    try {
        auto viewer = record.inlineScroll.get();
        auto back = record.scrollBack.get();
        auto next = record.scrollForward.get();
        if (!viewer || !back || !next || record.groups.empty()) {
            HideInlineNavigation(record);
            return;
        }
        const double range = viewer.ScrollableWidth();
        const double offset = viewer.HorizontalOffset();
        const bool overflow = std::isfinite(range) && range > 1;
        auto visibility = overflow ? x::Visibility::Visible : x::Visibility::Collapsed;
        if (back.Visibility() != visibility) back.Visibility(visibility);
        if (next.Visibility() != visibility) next.Visibility(visibility);
        const bool canBack = overflow && offset > 1;
        const bool canNext = overflow && offset < range-1;
        if (back.IsEnabled() != canBack) back.IsEnabled(canBack);
        if (next.IsEnabled() != canNext) next.IsEnabled(canNext);
        if (record.scrollOverflow != overflow) {
            record.scrollOverflow = overflow;
            ETG_LOG(L"ETG overflow: navigation=%d range=%.1f viewport=%.1f",
                int(overflow),range,viewer.ViewportWidth());
        }
    } catch (...) { HideInlineNavigation(record); }
}

void PositionInlineChips(HeaderRecord& record) {
    if (!GroupsActive() || record.nativeAutoBusy || record.inlineBusy || record.inlineUnavailable) return;
    if (record.inlineSlots.empty()) { UpdateInlineNavigation(record); return; }
    auto host = record.inlineHost.get();
    auto list = record.inlineList.get();
    auto canvas = record.inlineCanvas.get();
    if (!host || !list || !canvas) return;
    // Clip to the real native ScrollViewer, not its outer ListView
    // (which can also contain native scroll buttons).
    auto origin = list.TransformToVisual(host).TransformPoint({0,0});
    double minX = origin.X, maxX = minX + list.ActualWidth();
    try {
        if (auto viewer = record.inlineScroll.get()) if (viewer.ActualWidth() > 0) {
            auto pos = viewer.TransformToVisual(host).TransformPoint({0,0});
            minX = (std::max)(minX,double(pos.X));
            maxX = (std::min)(maxX,double(pos.X)+viewer.ActualWidth());
        }
    } catch (...) {}
    unsigned offscreen = 0;
    for (auto const& slot : record.inlineSlots) {
        auto chip = slot.button.get();
        auto anchor = slot.anchor.get();
        if (!chip) continue;
        bool visible = false;
        if (anchor && anchor.Visibility() == x::Visibility::Visible && anchor.ActualWidth() > 0) {
            auto pos = anchor.TransformToVisual(host).TransformPoint({0,0});
            auto left = slot.trailing ? pos.X + anchor.ActualWidth() + slot.offset :
                pos.X - slot.offset - slot.width;
            auto top = pos.Y + (anchor.ActualHeight() - 28)/2;
            // Never draw over the global Groups button, add tab button or
            // scrolling controls. Offscreen headers remain in Groups menu.
            visible = left >= minX - 0.5 && left + slot.width <= maxX + 0.5 &&
                top >= -0.5 && top + 28 <= host.ActualHeight() + 0.5;
            if (visible) {
                if (std::abs(c::Canvas::GetLeft(chip)-left) > 0.25 ||
                    std::isnan(c::Canvas::GetLeft(chip))) c::Canvas::SetLeft(chip,left);
                if (std::abs(c::Canvas::GetTop(chip)-top) > 0.25 ||
                    std::isnan(c::Canvas::GetTop(chip))) c::Canvas::SetTop(chip,top);
            }
        }
        const auto vis = visible ? x::Visibility::Visible : x::Visibility::Collapsed;
        if (chip.Visibility() != vis) chip.Visibility(vis);
        if (!visible) ++offscreen;
    }
    UpdateInlineNavigation(record);
    if (record.offscreenHeaders != offscreen) {
        record.offscreenHeaders = offscreen;
        auto viewer = record.inlineScroll.get();
        ETG_LOG(L"ETG overflow: offscreen=%u total=%u scrollable=%.1f",
            offscreen,unsigned(record.inlineSlots.size()),viewer ? viewer.ScrollableWidth() : 0.0);
    }
}

void ConnectInlineScroll(std::shared_ptr<HeaderRecord> const& record) noexcept {
    if (record->scrollViewUnavailable || record->inlineScroll.get()) return;
    try {
        auto list = record->inlineList.get();
        if (!list) return;
        auto viewer = FindNamedVisual(list,L"ScrollViewer",8).try_as<c::ScrollViewer>();
        if (!viewer) return;
        record->inlineScroll = winrt::make_weak(viewer);
        std::weak_ptr<HeaderRecord> weak = record;
        record->scrollViewToken = viewer.ViewChanged([weak](auto const&,auto const&) {
            try { if (auto state = weak.lock()) PositionInlineChips(*state); } catch (...) {}
        });
        record->scrollViewRegistered = true;
    } catch (...) {
        record->scrollViewUnavailable = true;
        HideInlineNavigation(*record);
        ETG_LOG(L"ETG overflow: native scroll discovery unavailable 0x%08X",unsigned(winrt::to_hresult()));
    }
}

void ScrollNativeTabs(std::shared_ptr<HeaderRecord> const& record, int direction) noexcept {
    try {
        if (!GroupsActive() || record->nativeAutoBusy || record->nativeOrderProbe ||
            record->groupBatchBusy || record->dragGroup) return;
        auto viewer = record->inlineScroll.get();
        if (!viewer || viewer.ScrollableWidth() <= 1) return;
        const auto distance = (std::max)(72.0,viewer.ViewportWidth()*0.65);
        const auto target = (std::max)(0.0,(std::min)(viewer.ScrollableWidth(),
            viewer.HorizontalOffset()+direction*distance));
        viewer.ChangeView(target,nullptr,nullptr,true);
        PositionInlineChips(*record);
    } catch (...) {}
}

bool EnsureInlineHost(std::shared_ptr<HeaderRecord> const& record, c::TabView const& tab) {
    if (record->inlineUnavailable) return false;
    if (auto canvas = record->inlineCanvas.get()) {
        auto host = record->inlineHost.get();
        if (host && x::Media::VisualTreeHelper::GetParent(canvas) == host.as<x::DependencyObject>()) return true;
        RemoveInlineHost(*record);
    }
    auto grid = FindNamedVisual(tab,L"TabContainerGrid",7).try_as<c::Grid>();
    auto list = FindNamedVisual(grid,L"TabListView",5);
    if (!grid || !list) {
        if (!record->inlineMissingLogged) {
            record->inlineMissingLogged = true;
            ETG_LOG(L"ETG inline: template anchors not found grid=%d list=%d; keeping header",
                    int(bool(grid)),int(bool(list)));
        }
        return false;
    }
    c::Canvas canvas;
    canvas.HorizontalAlignment(x::HorizontalAlignment::Stretch);
    canvas.VerticalAlignment(x::VerticalAlignment::Stretch);
    c::Grid::SetColumnSpan(canvas, static_cast<int32_t>((std::max)(1u,grid.ColumnDefinitions().Size())));
    c::Grid::SetRowSpan(canvas, static_cast<int32_t>((std::max)(1u,grid.RowDefinitions().Size())));
    record->inlineHost = winrt::make_weak(grid);
    record->inlineList = winrt::make_weak(list);
    record->inlineCanvas = winrt::make_weak(canvas);
    grid.Children().Append(canvas);
    std::weak_ptr<HeaderRecord> weak = record;
    record->inlineLayoutToken = tab.LayoutUpdated([weak](auto const&, auto const&) {
        try {
            if (auto state = weak.lock()) {
                if (!GroupsActive() || state->inlineBusy || state->nativeAutoBusy ||
                    state->groupBatchBusy || state->nativeOrderProbe || state->dragGroup) return;
                ConnectInlineScroll(state);
                RefreshViewportLimit(*state);
                RefreshInlineWidths(*state);
                PositionInlineChips(*state);
            }
        }
        catch (...) {
            if (auto state = weak.lock()) {
                state->inlineUnavailable = true;
                state->queue.TryEnqueue([state]() noexcept {
                    RemoveInlineHost(*state);
                    ETG_LOG(L"ETG inline: layout failed; restored fallback header");
                });
            }
        }
    });
    record->inlineLayoutRegistered = true;
    ETG_LOG(L"ETG inline: found native TabContainerGrid and TabListView");
    // Log the native source capability used by the guarded reorder experiment.
    try {
        auto source = tab.TabItemsSource();
        if (source) {
            auto vector = source.try_as<winrt::Windows::Foundation::Collections::IVector<Inspectable>>();
            ETG_LOG(L"ETG inline: source=%s IVector<IInspectable>=%d",
                    winrt::get_class_name(source).c_str(),int(bool(vector)));
        } else ETG_LOG(L"ETG inline: TabItemsSource is null");
    } catch (...) { ETG_LOG(L"ETG inline: source capability unavailable"); }
    return true;
}

struct InlineAnchorPlan {
    uint64_t id;
    size_t index;
    bool trailing;
};

// The collapsed group keeps its original insertion boundary by borrowing
// space from the next visible tab, or the right edge of the last visible tab.
std::vector<InlineAnchorPlan> PlanInlineAnchors(
    std::vector<uint64_t> const& memberships, std::vector<bool> const& visible) {
    std::vector<InlineAnchorPlan> plans;
    if (memberships.size() != visible.size()) return plans;
    for (size_t i = 0; i < memberships.size(); ++i) {
        auto id = memberships[i];
        if (!id) continue;
        bool seen = false;
        for (auto const& plan : plans) if (plan.id == id) { seen=true; break; }
        if (seen) continue;
        size_t anchor = i;
        while (anchor < visible.size() && !visible[anchor]) ++anchor;
        if (anchor < visible.size()) plans.push_back({id,anchor,false});
        else {
            anchor = i;
            while (anchor > 0 && !visible[anchor]) --anchor;
            if (visible[anchor]) plans.push_back({id,anchor,true});
        }
    }
    return plans;
}

void RefreshInlinePlacement(std::shared_ptr<HeaderRecord> const& record,
                            c::TabView const& tab, std::vector<NativeVisual> const& visuals) {
    if (record->inlineBusy || record->dragGroup || record->inlineUnavailable) return;
    try {
        if (record->groups.empty()) {
            if (record->inlineCanvas.get()) RemoveInlineHost(*record);
            return;
        }
        if (!EnsureInlineHost(record,tab)) return;
        std::vector<uint64_t> memberships;
        std::vector<bool> visible;
        for (auto const& v : visuals) {
            memberships.push_back(v.groupId);
            visible.push_back(v.container && v.container.Visibility() == x::Visibility::Visible);
        }
        auto plans = PlanInlineAnchors(memberships,visible);
        struct Desired {uint64_t id; c::TabViewItem anchor; c::Button button; double width; bool trailing;};
        std::vector<Desired> desired;
        for (auto const& plan : plans) {
            auto group = FindGroup(*record,plan.id);
            if (!group) continue;
            if (!group->collapsed && (plan.trailing || memberships[plan.index] != plan.id)) continue;
            auto anchor = visuals[plan.index].container;
            if (!anchor) continue;
            bool own = false;
            for (auto const& m : record->inlineMargins)
                if (m.tab.get() == anchor && SameMargin(anchor.Margin(),m.applied)) { own=true; break; }
            if (!own && anchor.ReadLocalValue(x::FrameworkElement::MarginProperty()) != x::DependencyProperty::UnsetValue())
                continue; // Never replace an Explorer/other mod binding.
            for (auto const& v : record->chipVisuals) if (v.id == plan.id)
                if (auto chip = v.button.get()) {
                    const double width = (std::min)(165.0,(std::max)(106.0,88.0+6.0*group->name.size()));
                    desired.push_back({plan.id,anchor,chip,width,plan.trailing});
                    break;
                }
        }
        bool same = desired.size() == record->inlineSlots.size();
        if (same) for (size_t i=0;i<desired.size();++i) {
            auto const& d=desired[i];
            auto const& old=record->inlineSlots[i];
            if (d.id!=old.id || d.anchor!=old.anchor.get() || d.button!=old.button.get() ||
                d.width!=old.width || d.trailing!=old.trailing) {same=false;break;}
        }
        if (same) {
            ConnectInlineScroll(record);
            RefreshViewportLimit(*record);
            RefreshInlineWidths(*record);
            PositionInlineChips(*record);
            return;
        }

        ResetInlinePlacement(*record);
        auto canvas = record->inlineCanvas.get();
        auto chips = record->chips.get();
        auto scroll = record->chipScroll.get();
        if (!canvas || !chips || !scroll) return;
        record->inlineBusy = true;
        // Accumulate margins per anchor, then place each group within its gap.
        for (auto const& d : desired) {
            double leading = 0, trailing = 0;
            for (auto const& other : desired) if (other.anchor == d.anchor) {
                if (other.trailing) trailing += other.width+6;
                else leading += other.width+6;
            }
            bool found = false;
            for (auto const& m : record->inlineMargins) if (m.tab.get()==d.anchor) {found=true;break;}
            if (!found) {
                if (d.anchor.ReadLocalValue(x::FrameworkElement::MarginProperty()) != x::DependencyProperty::UnsetValue()) continue;
                auto original = d.anchor.Margin();
                auto value = original;
                value.Left += leading;
                value.Right += trailing;
                record->inlineMargins.push_back({winrt::make_weak(d.anchor),original,value});
                d.anchor.Margin(value);
            }
            double offset = 3;
            // Leading headers are ordered from left to right; trailing headers
            // are placed from the right edge of the preceding tab.
            bool passed = false;
            for (auto const& other : desired) if (other.anchor==d.anchor && other.trailing==d.trailing) {
                if (other.id==d.id) {passed=true;continue;}
                if (d.trailing ? !passed : passed) offset += other.width+6;
            }
            uint32_t index = 0;
            if (!chips.Children().IndexOf(d.button,index)) continue;
            chips.Children().RemoveAt(index);
            for (auto const& v : record->chipVisuals) if (v.id==d.id)
                if (auto grip = v.grip.get()) grip.Visibility(x::Visibility::Visible);
            d.button.Width(d.width);
            // Keep measured size; initial position is updated on native layout.
            d.button.Visibility(x::Visibility::Collapsed);
            canvas.Children().Append(d.button);
            record->inlineSlots.push_back({d.id,winrt::make_weak(d.anchor),winrt::make_weak(d.button),
                                          offset,d.width,d.trailing});
        }
        scroll.Visibility(chips.Children().Size() ? x::Visibility::Visible : x::Visibility::Collapsed);
        record->inlineBusy = false;
        ConnectInlineScroll(record);
        RefreshViewportLimit(*record);
        RefreshInlineWidths(*record);
        UpdateInlineNavigation(*record);
        ETG_LOG(L"ETG inline: anchored %u group headers",unsigned(record->inlineSlots.size()));
        // LayoutUpdated will place the chips after the reserved space is measured.
    } catch (...) {
        record->inlineBusy = false;
        record->inlineUnavailable = true;
        RemoveInlineHost(*record);
        ETG_LOG(L"ETG inline: placement unavailable; restored fallback 0x%08X",unsigned(winrt::to_hresult()));
    }
}

void RefreshChips(std::shared_ptr<HeaderRecord> const& record) {
    auto chips = record->chips.get();
    auto scroll = record->chipScroll.get();
    if (!chips || !scroll || record->dragGroup) return;
    std::wstring signature;
    for (auto const& g : record->groups)
        signature += std::to_wstring(g.id) + L":" + std::to_wstring(g.color) + L":" +
            std::to_wstring(g.members.size()) + L":" + (g.collapsed ? L"1:" : L"0:") +
            std::to_wstring(g.name.size()) + L":" + g.name + L";";
    if (record->chipSignature == signature) return;
    ResetInlinePlacement(*record);
    ClearChipMenus(*record);
    record->chipVisuals.clear();
    chips.Children().Clear();
    std::weak_ptr<HeaderRecord> weak = record;
    for (auto const& g : record->groups) {
        c::Button chip;
        chip.Height(28);
        chip.MaxWidth(165);
        chip.Padding(x::Thickness{7,2,7,2});
        chip.CornerRadius(x::CornerRadius{6,6,6,6});
        auto const& rgb = kColors[g.color % ARRAYSIZE(kColors)];
        chip.BorderBrush(x::Media::SolidColorBrush(winrt::Windows::UI::Color{255,rgb.r,rgb.g,rgb.b}));
        chip.BorderThickness(x::Thickness{1,1,1,1});
        c::StackPanel content;
        content.Orientation(c::Orientation::Horizontal);
        content.Spacing(5);
        c::Border groupGrip{nullptr};
        if (!g.members.empty()) {
            // An unobtrusive dedicated grip avoids stealing native tab drags.
            c::Border grip;
            groupGrip = grip;
            grip.Background(x::Media::SolidColorBrush(winrt::Windows::UI::Color{0,0,0,0}));
            grip.Width(13);
            grip.VerticalAlignment(x::VerticalAlignment::Stretch);
            c::TextBlock dots;
            dots.Text(L"\u22EE");
            dots.FontSize(16);
            dots.HorizontalAlignment(x::HorizontalAlignment::Center);
            dots.VerticalAlignment(x::VerticalAlignment::Center);
            grip.Child(dots);
            ConnectGroupGrip(record,grip,g.id);
            content.Children().Append(grip);
        }
        auto dot = ColorIcon(g.color);
        dot.FontSize(10);
        content.Children().Append(dot);
        c::TextBlock label;
        label.FontSize(12);
        label.MaxWidth(92);
        label.TextTrimming(x::TextTrimming::CharacterEllipsis);
        label.Text(winrt::hstring(g.name + L" (" + std::to_wstring(g.members.size()) + L")"));
        content.Children().Append(label);
        c::TextBlock caret;
        caret.FontSize(11);
        caret.Text(g.collapsed ? L"\u25B8" : L"\u25BE");
        content.Children().Append(caret);
        chip.Content(content);
        auto id = g.id;
        x::Automation::AutomationProperties::SetName(chip, winrt::hstring(
            g.name + (g.collapsed ? L", expand group" : L", collapse group")));
        c::ToolTipService::SetToolTip(chip, winrt::box_value(winrt::hstring(
            g.name + (g.collapsed ? L" - click to expand" : L" - click to collapse (one tab must remain visible)") + L"; drag grip to move group; right-click for tabs")));
        chip.Click([weak,id](auto const&, auto const&) {
            try { if (auto state = weak.lock()) ToggleGroup(state,id); }
            catch (...) { ETG_LOG(L"ETG visual: toggle failed 0x%08X", unsigned(winrt::to_hresult())); }
        });
        ConnectChipMenu(record, chip, id);
        winrt::weak_ref<c::Border> gripWeak;
        if (groupGrip) gripWeak = winrt::make_weak(groupGrip);
        record->chipVisuals.push_back({id,winrt::make_weak(chip),gripWeak});
        chips.Children().Append(chip);
    }
    scroll.Visibility(record->groups.empty() ? x::Visibility::Collapsed : x::Visibility::Visible);
    record->chipSignature = std::move(signature);
}

// The observed Explorer source exposes IVector<IInspectable>. WinUI's own
// TabView::UpdateTabIndex uses RemoveAt/InsertAt of the same data item for
// in-strip reorder (microsoft/microsoft-ui-xaml, controls/dev/TabView/TabView.cpp).
// Our native-drag diagnostics also showed the same identities and two item
// events. Explorer's private model is not a public contract, so this is a
// deliberately narrow, verified, fail-open experiment, not a general vector sort.
using NativeItemVector = winrt::Windows::Foundation::Collections::IVector<Inspectable>;

bool MatchesNativeOrder(c::TabView const& tab, Inspectable const& source,
                        NativeItemVector const& items,
                        std::vector<Inspectable> const& expected) noexcept {
    try {
        if (tab.TabItemsSource() != source || items.Size() != expected.size()) return false;
        for (size_t i = 0; i < expected.size(); ++i)
            if (items.GetAt(static_cast<uint32_t>(i)) != expected[i]) return false;
        return true;
    } catch (...) { return false; }
}

NativeLayoutMetrics MeasureNativeLayout(c::TabView const& tab,
                                       std::vector<NativeVisual> const& visuals) {
    NativeLayoutMetrics metrics;
    metrics.viewWidth = tab.ActualWidth();
    for (auto const& v : visuals) {
        if (v.container && v.container.Visibility() == x::Visibility::Visible &&
            v.container.ActualWidth() > 0) {
            metrics.meanTabWidth += v.container.ActualWidth();
            ++metrics.visibleCount;
        }
    }
    if (metrics.visibleCount) metrics.meanTabWidth /= metrics.visibleCount;
    return metrics;
}

// Do not force a width calculation for a resize, a change in the visible
// tab count, small normal changes in spacing, or unrealized tab containers.
bool NeedsNativeWidthRefresh(NativeLayoutMetrics const& before,
                             NativeLayoutMetrics const& after) {
    return before.visibleCount > 0 && before.visibleCount == after.visibleCount &&
        std::isfinite(before.viewWidth) && std::isfinite(after.viewWidth) &&
        std::isfinite(before.meanTabWidth) && std::isfinite(after.meanTabWidth) &&
        before.viewWidth > 0 && after.viewWidth > 0 &&
        std::abs(before.viewWidth - after.viewWidth) <= 2.0 &&
        after.meanTabWidth > 0 && before.meanTabWidth - after.meanTabWidth > 20.0 &&
        after.meanTabWidth < before.meanTabWidth * 0.88;
}

struct NativeAutoGuard {
    HeaderRecord& record;
    NativeAutoGuard(HeaderRecord& state, uint32_t from, uint32_t to) : record(state) {
        record.nativeAutoBusy = true;
        record.nativeAutoChanges = 0;
        record.nativeAutoFrom = from;
        record.nativeAutoTo = to;
        record.nativeAutoEventsMatch = true;
    }
    ~NativeAutoGuard() { record.nativeAutoBusy = false; }
};

// Return true if owned visuals were cleared; the caller must refresh from
// a fresh source/container snapshot, never continue using the old visuals.
bool TryApplyContiguousOrder(std::shared_ptr<HeaderRecord> const& record,
        c::TabView const& tab, std::vector<NativeVisual> const& visuals,
        PendingTabOrder const& plan) {
    if (!plan.group || !plan.changed) return false;
    if (record->nativeAutoDisabled || record->nativeAutoBusy || record->nativeOrderProbe ||
        record->dragGroup || !record->queue.HasThreadAccess() || !GroupsActive() ||
        !tab.CanReorderTabs() || !record->itemsRegistered ||
        !record->nativeDragStartRegistered || !record->nativeDragCompleteRegistered) {
        ETG_LOG(L"ETG auto: unavailable or active drag; membership retained");
        return false;
    }
    size_t destination = 0;
    if (plan.order.size() != visuals.size() ||
        !FindSingleAddedMove(plan.order, plan.added, destination) ||
        destination == plan.added) {
        ETG_LOG(L"ETG auto: plan needs more than one added-item move; membership retained");
        return false;
    }
    auto source = tab.TabItemsSource();
    if (!source || winrt::get_class_name(source) !=
        L"Windows.Foundation.Collections.IObservableVector`1<FileExplorerExtensions.FileExplorerTabItemControlVM>") {
        ETG_LOG(L"ETG auto: unverified source type; membership retained");
        return false;
    }
    auto items = source.try_as<NativeItemVector>();
    if (!items) {
        ETG_LOG(L"ETG auto: source has no writable vector projection; membership retained");
        return false;
    }
    // Capture a strong ref to each existing native data item for this one
    // synchronous operation; no replacement or title/path-based reconstruction.
    std::vector<Inspectable> before, expected;
    before.reserve(visuals.size());
    expected.reserve(visuals.size());
    for (auto const& v : visuals) {
        if (!v.item || std::find(before.begin(), before.end(), v.item) != before.end()) {
            ETG_LOG(L"ETG auto: invalid or duplicate identity; membership retained");
            return false;
        }
        before.push_back(v.item);
    }
    for (auto index : plan.order) expected.push_back(before[index]);
    auto selected = tab.SelectedItem();
    if (!selected || std::find(before.begin(), before.end(), selected) == before.end() ||
        !MatchesNativeOrder(tab,source,items,before)) {
        ETG_LOG(L"ETG auto: source or selection changed; membership retained");
        return false;
    }
    auto moving = before[plan.added];
    auto removed = before;
    removed.erase(removed.begin() + plan.added);
    auto from = static_cast<uint32_t>(plan.added);
    auto to = static_cast<uint32_t>(destination);
    std::vector<winrt::weak_ref<Inspectable>> weakExpected;
    weakExpected.reserve(expected.size());
    for (auto const& item : expected) weakExpected.push_back(winrt::make_weak(item));
    auto weakSelected = winrt::make_weak(selected);

    {
        NativeAutoGuard guard(*record,from,to);
        // Keep the native header width stable during the two item notifications.
        // Group data and collapse flags survive; only owned per-tab visuals reset.
        record->nativeLayoutBefore = MeasureNativeLayout(tab,visuals);
        ++record->nativeLayoutGeneration;
        record->nativeLayoutPending = true;
        PrepareForNativeMove(*record);
        // Revalidate after UI cleanup, before performing any collection write.
        if (!GroupsActive() || !MatchesNativeOrder(tab,source,items,before) ||
            tab.SelectedItem() != selected) {
            ETG_LOG(L"ETG auto: source or selection changed during cleanup; no write");
        } else {
            ETG_LOG(L"ETG auto: moving existing item from=%u to=%u selected=%d",
                from+1,to+1,int(moving == selected));
            bool operationError = false;
            try {
                items.RemoveAt(from);
                // Do not insert into a source whose identity/order changed in
                // an unexpected way while Explorer processed the removal.
                if (MatchesNativeOrder(tab,source,items,removed)) items.InsertAt(to,moving);
                else {
                    operationError = true;
                    ETG_LOG(L"ETG auto: unexpected intermediate order; insertion skipped");
                }
            } catch (...) {
                operationError = true;
                ETG_LOG(L"ETG auto: native move threw 0x%08X", unsigned(winrt::to_hresult()));
            }
            // If exactly our single removal succeeded but insertion did not,
            // best-effort recovery uses the SAME item at its original index.
            // Never remove another item, clear, or replace a collection to recover.
            if (!MatchesNativeOrder(tab,source,items,expected) &&
                MatchesNativeOrder(tab,source,items,removed)) {
                try {
                    items.InsertAt(from,moving);
                    ETG_LOG(L"ETG auto: attempted original-position recovery");
                } catch (...) {
                    ETG_LOG(L"ETG auto: recovery threw 0x%08X", unsigned(winrt::to_hresult()));
                }
            }
            bool targetMatches = MatchesNativeOrder(tab,source,items,expected);
            bool originalMatches = MatchesNativeOrder(tab,source,items,before);
            bool selectionMatches = false;
            if (targetMatches || originalMatches) {
                try {
                    // Selection is by the actual original item, not old index.
                    if (tab.SelectedItem() != selected) tab.SelectedItem(selected);
                    selectionMatches = tab.SelectedItem() == selected;
                } catch (...) {
                    ETG_LOG(L"ETG auto: selection restoration failed 0x%08X", unsigned(winrt::to_hresult()));
                }
            }
            // Recheck after selection callbacks. Stop all further automatic
            // writes for this window on any unexpected result.
            targetMatches = MatchesNativeOrder(tab,source,items,expected);
            originalMatches = MatchesNativeOrder(tab,source,items,before);
            record->nativeAutoDisabled = operationError || !targetMatches ||
                !selectionMatches || record->nativeAutoChanges != 2 || !record->nativeAutoEventsMatch;
            ETG_LOG(L"ETG auto: source-match=%d original-match=%d selection=%d item-events=%u event-match=%d disabled=%d",
                int(targetMatches),int(originalMatches),int(selectionMatches),
                record->nativeAutoChanges,int(record->nativeAutoEventsMatch),int(record->nativeAutoDisabled));
            if (targetMatches) {
                record->nativeAutoExpected = std::move(weakExpected);
                record->nativeAutoSelected = weakSelected;
            }
            if (!targetMatches && !originalMatches)
                ETG_LOG(L"ETG auto: WARNING unexpected native source; automatic moves disabled, inspect tabs");
        }
    }
    ScheduleVisualRefresh(record);
    return true;
}

// A whole-group move is an explicitly planned series of the same verified
// Stage 5B3 single-item operation. Each step must match the full native order
// and the original selection before a subsequent write. No bulk clear/replace,
// closing/reopening, or additional writes after an unexpected result.
struct GroupBatchGuard {
    HeaderRecord& record;
    explicit GroupBatchGuard(HeaderRecord& state): record(state) {record.groupBatchBusy=true;}
    ~GroupBatchGuard() {record.groupBatchBusy=false;}
};

bool TryApplyGroupBlock(std::shared_ptr<HeaderRecord> const& record,
                        c::TabView const& tab, std::vector<NativeVisual> const& visuals) {
    if(!record->pendingBlockGroup) return false;
    auto group=record->pendingBlockGroup;
    auto boundary=record->pendingBlockBoundary;
    auto snapshot=std::move(record->pendingBlockBefore);
    record->pendingBlockBefore.clear();
    record->pendingBlockGroup=0;
    if(record->nativeAutoDisabled || record->nativeOrderProbe || record->nativeAutoBusy ||
       record->dragGroup || snapshot.size()!=visuals.size()) {
        ETG_LOG(L"ETG block: stale or unavailable group drag; no changes");return false;
    }
    std::vector<uint64_t> memberships;
    std::vector<Inspectable> expected;
    for(size_t i=0;i<visuals.size();++i) {
        if(snapshot[i].get()!=visuals[i].item) {
            ETG_LOG(L"ETG block: native order changed before drop; no changes");return false;
        }
        memberships.push_back(visuals[i].groupId);
        expected.push_back(visuals[i].item);
    }
    auto plan=PlanGroupBlockOrder(memberships,group,boundary);
    if(!plan.valid || plan.moves.empty() || plan.moves.size()>64) {
        ETG_LOG(L"ETG block: invalid, unchanged, scattered or overly large plan; no changes");return false;
    }
    auto selected=tab.SelectedItem();
    if(!selected) return false;
    auto baseline=MeasureNativeLayout(tab,visuals);
    size_t completed=0;
    bool touched=false;
    {
        GroupBatchGuard guard(*record);
        for(auto move:plan.moves) {
            if(!GroupsActive() || record->nativeAutoDisabled) break;
            auto current=SnapshotTabs(*record,tab);
            bool exact=current.size()==expected.size() && tab.SelectedItem()==selected;
            if(exact) for(size_t i=0;i<current.size();++i)
                if(current[i].item!=expected[i]) {exact=false;break;}
            if(!exact || move.from>=current.size() || current[move.from].groupId!=group) break;
            auto order=IdentityOrder(current.size());
            if(!ApplyIndexMove(order,move)) break;
            std::vector<Inspectable> next;
            for(auto index:order) next.push_back(expected[index]);
            PendingTabOrder single{group,move.from,std::move(order),true};
            if(!TryApplyContiguousOrder(record,tab,current,single)) break;
            touched=true;
            auto after=SnapshotTabs(*record,tab);
            exact=after.size()==next.size() && tab.SelectedItem()==selected;
            if(exact) for(size_t i=0;i<after.size();++i)
                if(after[i].item!=next[i]) {exact=false;break;}
            if(!exact || record->nativeAutoDisabled) break;
            expected=std::move(next);
            ++completed;
        }
        if(touched) {
            // Keep the first pre-drag measurement, not a transient measurement
            // while the group's owned margins/visibility were cleared.
            record->nativeLayoutBefore=baseline;
            record->nativeLayoutPending=true;
        }
        if(completed!=plan.moves.size() && touched) record->nativeAutoDisabled=true;
        if(completed==plan.moves.size()) {
            // Native tab order remains authoritative; keep the dropdown/fallback
            // group order consistent as well. Empty groups stay at the end.
            auto actual=SnapshotTabs(*record,tab);
            auto first=[&](uint64_t id) {
                for(size_t i=0;i<actual.size();++i) if(actual[i].groupId==id) return i;
                return actual.size();
            };
            std::stable_sort(record->groups.begin(),record->groups.end(),[&](Group const& a,Group const& b){
                return first(a.id)<first(b.id);
            });
            record->chipSignature.clear();
        }
        ETG_LOG(L"ETG block: completed=%u planned=%u selection=%d disabled=%d",
            unsigned(completed),unsigned(plan.moves.size()),int(tab.SelectedItem()==selected),
            int(record->nativeAutoDisabled));
        if(completed!=plan.moves.size() && touched)
            ETG_LOG(L"ETG block: stopped at last verified step; inspect native order");
    }
    if(touched) ScheduleVisualRefresh(record);
    return touched;
}

// A queued refresh uses freshly resolved containers after native notifications
// have settled. This readback is diagnostic only; never force a second reorder.
void VerifyAutoOrder(HeaderRecord& record, c::TabView const& tab,
                     std::vector<NativeVisual> const& visuals, bool newUserDrag = false) {
    if (record.nativeAutoExpected.empty()) return;
    auto expected = std::move(record.nativeAutoExpected);
    record.nativeAutoExpected.clear();
    auto selected = record.nativeAutoSelected.get();
    record.nativeAutoSelected = winrt::weak_ref<Inspectable>{};
    bool matches = expected.size() == visuals.size();
    if (matches) for (size_t i=0; i<visuals.size(); ++i)
        if (expected[i].get() != visuals[i].item) { matches = false; break; }
    const bool selection = selected && tab.SelectedItem() == selected;
    if (!matches || (!selection && !newUserDrag)) record.nativeAutoDisabled = true;
    ETG_LOG(L"ETG auto: settled source-match=%d selection=%d count=%u disabled=%d",
        int(matches),int(selection),unsigned(visuals.size()),int(record.nativeAutoDisabled));
}

// Native TabView has a width-mode change callback that recalculates all
// tab widths. Use it only for a measured, large equal-width regression, after
// the final header layout has settled. Never replace a binding or unfamiliar
// local value, and restore exactly the previous dependency-property value.
bool RefreshNativeEqualWidths(c::TabView const& tab) noexcept {
    using Mode = c::TabViewWidthMode;
    try {
        if (tab.TabWidthMode() != Mode::Equal) return false;
        auto property = c::TabView::TabWidthModeProperty();
        auto local = tab.ReadLocalValue(property);
        const bool unset = local == x::DependencyProperty::UnsetValue();
        if (tab.GetBindingExpression(property) ||
            (!unset && winrt::unbox_value_or<Mode>(local,Mode::Compact) != Mode::Equal)) {
            ETG_LOG(L"ETG layout: width mode bound or unfamiliar; skipped native width refresh");
            return false;
        }
        bool temporarySet = false;
        try {
            tab.TabWidthMode(Mode::SizeToContent);
            temporarySet = true;
        } catch (...) {
            ETG_LOG(L"ETG layout: temporary width mode failed 0x%08X",unsigned(winrt::to_hresult()));
        }
        // Even if the setter threw after applying the value, restore it.
        // If a different owner changed the mode while the callback ran, do
        // not overwrite that owner's value.
        try {
            if (tab.TabWidthMode() == Mode::SizeToContent && !tab.GetBindingExpression(property)) {
                if (unset) tab.ClearValue(property);
                else tab.SetValue(property,local);
            }
            auto restoredLocal = tab.ReadLocalValue(property);
            const bool restored = tab.TabWidthMode() == Mode::Equal &&
                (unset ? restoredLocal == x::DependencyProperty::UnsetValue() :
                 winrt::unbox_value_or<Mode>(restoredLocal,Mode::Compact) == Mode::Equal);
            ETG_LOG(L"ETG layout: width mode refreshed=%d restored=%d",
                int(temporarySet),int(restored));
            return temporarySet && restored;
        } catch (...) {
            ETG_LOG(L"ETG layout: width mode restoration failed 0x%08X",unsigned(winrt::to_hresult()));
        }
    } catch (...) {
        ETG_LOG(L"ETG layout: native width refresh unavailable 0x%08X",unsigned(winrt::to_hresult()));
    }
    return false;
}

void QueuePostMoveLayout(std::shared_ptr<HeaderRecord> const& record) {
    if (!record->nativeLayoutPending || !GroupsActive()) return;
    record->nativeLayoutPending = false;
    auto before = record->nativeLayoutBefore;
    auto generation = record->nativeLayoutGeneration;
    std::weak_ptr<HeaderRecord> weak = record;
    record->queue.TryEnqueue(d::DispatcherQueuePriority::Low,[weak,before,generation]() noexcept {
        try {
            auto state = weak.lock();
            if (!GroupsActive() || !state || state->nativeAutoBusy || state->groupBatchBusy || state->nativeOrderProbe ||
                state->dragGroup || state->nativeLayoutGeneration != generation) return;
            auto tab = state->tab.get();
            auto header = state->header.get();
            if (!tab || !header || tab.TabStripHeader() != header.as<Inspectable>()) return;
            // Run once, after the normal queued visual pass reinstalled the
            // inline margins and accent overlays on the fresh containers.
            auto reflow = [&]() {
                if (auto list = state->inlineList.get()) list.InvalidateMeasure();
                if (auto host = state->inlineHost.get()) host.InvalidateMeasure();
                tab.InvalidateMeasure();
                tab.UpdateLayout();
            };
            reflow();
            auto settled = MeasureNativeLayout(tab,SnapshotTabs(*state,tab));
            bool refreshed = false;
            if (state->inlineWidths.empty() && NeedsNativeWidthRefresh(before,settled)) {
                refreshed = RefreshNativeEqualWidths(tab);
                if (refreshed) reflow();
            }
            auto after = MeasureNativeLayout(tab,SnapshotTabs(*state,tab));
            ETG_LOG(L"ETG layout: before=%.1f settled=%.1f after=%.1f count=%u refreshed=%d",
                before.meanTabWidth,settled.meanTabWidth,after.meanTabWidth,after.visibleCount,int(refreshed));
            // Some moved containers are not fully realized until layout.
            // Recheck the accent and chip on the next regular visual pass.
            ScheduleVisualRefresh(state);
        } catch (...) {
            ETG_LOG(L"ETG layout: post-move repair failed 0x%08X",unsigned(winrt::to_hresult()));
        }
    });
}

void ApplyGroupVisuals(std::shared_ptr<HeaderRecord> const& record) {
    if (!GroupsActive() || record->nativeAutoBusy || record->groupBatchBusy || record->nativeOrderProbe || record->dragGroup) return;
    auto tab = record->tab.get();
    auto header = record->header.get();
    if (!tab || !header || tab.TabStripHeader() != header.as<Inspectable>()) return;
    PruneGroups(*record, tab);
    auto visuals = SnapshotTabs(*record, tab);
    try {
        VerifyAutoOrder(*record,tab,visuals);
        ApplyNativeDragMembership(*record,visuals);
        LogNativeOrderAfter(*record,visuals);
        if(TryApplyGroupBlock(record,tab,visuals)) return;
        auto plan = TakeContiguousPlan(*record,visuals);
        if (TryApplyContiguousOrder(record,tab,visuals,plan)) return;
    } catch (...) {
        record->nativeAutoDisabled = true;
        ETG_LOG(L"ETG auto: ordering check failed; future automatic moves disabled 0x%08X",
            unsigned(winrt::to_hresult()));
        // A failure after UI cleanup requires fresh container references.
        visuals = SnapshotTabs(*record,tab);
    }
    // Reflect the actual native order in each member list, including when
    // the experimental move is not available or was declined.
    if (!visuals.empty()) for (auto& group : record->groups) {
        std::vector<winrt::weak_ref<Inspectable>> ordered;
        for (auto const& visual : visuals) if (visual.groupId == group.id)
            ordered.push_back(winrt::make_weak(visual.item));
        if (ordered.size() == group.members.size()) group.members = std::move(ordered);
    }
    // Retain known names while members are hidden, but not after removal.
    auto& titles = record->memberTitles;
    titles.erase(std::remove_if(titles.begin(), titles.end(), [&](auto const& entry) {
        auto item = entry.item.get();
        if (!item) return true;
        for (auto const& group : record->groups) if (HasMember(group, item)) return false;
        return true;
    }), titles.end());
    for (auto const& v : visuals) if (v.groupId) MemberName(*record, tab, v.item);
    auto selected = tab.SelectedItem();
    // Keyboard shortcuts or native selection can activate a hidden item.
    // Auto-expand that group rather than leave the active tab invisible.
    for (auto& group : record->groups) {
        if (!group.collapsed) continue;
        if (group.members.empty() || HasMember(group, selected) || visuals.empty())
            group.collapsed = false;
        else for (auto const& v : visuals)
            if (v.groupId == group.id && !CanHide(*record, v)) { group.collapsed = false; break; }
    }
    // If the last visible tab was closed during a native selection transition,
    // fail open instead of leaving only collapsed groups.
    bool hasVisibleCandidate = false;
    for (auto const& v : visuals) if (!GroupHidden(*record, v.groupId)) {
        if (v.container && (v.container.Visibility() == x::Visibility::Visible ||
            OwnsHidden(*record, v))) { hasVisibleCandidate = true; break; }
    }
    if (!hasVisibleCandidate)
        for (auto& group : record->groups) group.collapsed = false;
    // Restore old containers first, including recycled/unassigned/closed tabs.
    auto& hidden = record->hidden;
    for (auto it = hidden.begin(); it != hidden.end();) {
        auto item = it->item.get();
        auto container = it->container.get();
        bool keep = false;
        if (item && container) for (auto const& v : visuals)
            if (v.item == item && v.container == container && GroupHidden(*record, v.groupId) &&
                item != selected) { keep = true; break; }
        if (keep) ++it;
        else { RevealHidden(*it); it = hidden.erase(it); }
    }
    for (auto const& v : visuals) {
        if (!v.container || v.item == selected || !GroupHidden(*record, v.groupId)) continue;
        if (OwnsHidden(*record, v)) {
            if (v.container.Visibility() == x::Visibility::Visible &&
                v.container.ReadLocalValue(x::UIElement::VisibilityProperty()) == x::DependencyProperty::UnsetValue())
                v.container.Visibility(x::Visibility::Collapsed);
        } else {
            hidden.push_back({winrt::make_weak(v.item),winrt::make_weak(v.container)});
            // Record ownership before setting the property for fail-open cleanup.
            v.container.Visibility(x::Visibility::Collapsed);
        }
    }
    RefreshAccents(*record, visuals);
    RefreshChips(record);
    RefreshInlinePlacement(record,tab,visuals);
    QueuePostMoveLayout(record);
}

void ScheduleVisualRefresh(std::shared_ptr<HeaderRecord> const& record) {
    if (!GroupsActive() || record->visualPending || !record->header.get()) return;
    record->visualPending = true;
    if (!record->queue.TryEnqueue([record]() noexcept {
        record->visualPending = false;
        try { ApplyGroupVisuals(record); }
        catch (...) {
            ETG_LOG(L"ETG visual: refresh failed, revealing owned tabs 0x%08X", unsigned(winrt::to_hresult()));
            for (auto& group : record->groups) group.collapsed = false;
            record->inlineUnavailable = true;
            ClearVisuals(*record);
            try { RefreshChips(record); } catch (...) {}
        }
    })) record->visualPending = false;
}

// Queue after the flyout click. Expand the real group first, then select
// the exact existing model item. Never create or navigate a new tab.
void QueueSelectMember(std::shared_ptr<HeaderRecord> const& record, uint64_t id,
                       winrt::weak_ref<Inspectable> target) {
    if (!GroupsActive()) return;
    record->queue.TryEnqueue([record, id, target]() noexcept {
        try {
            if (!GroupsActive()) return;
            auto tab = record->tab.get();
            auto header = record->header.get();
            auto item = target.get();
            if (!tab || !header || tab.TabStripHeader() != header.as<Inspectable>() ||
                !item || !ItemPresent(tab, item)) return;
            auto group = FindGroup(*record, id);
            if (!group || !HasMember(*group, item)) return;
            group->collapsed = false;
            ApplyGroupVisuals(record);
            // Revalidate after the native layout change; a stale menu click
            // must not select a closed or moved tab.
            if (!GroupsActive() || !ItemPresent(tab, item)) return;
            group = FindGroup(*record, id);
            if (!group || !HasMember(*group, item)) return;
            auto container = tab.ContainerFromItem(item).try_as<c::TabViewItem>();
            if (container && container.Visibility() != x::Visibility::Visible) {
                ETG_LOG(L"ETG groups: member visibility unavailable; selection skipped");
                return;
            }
            tab.SelectedItem(item);
            ETG_LOG(L"ETG groups: member selected=%d", int(tab.SelectedItem() == item));
            ScheduleVisualRefresh(record);
        } catch (...) {
            ETG_LOG(L"ETG groups: member selection failed 0x%08X", unsigned(winrt::to_hresult()));
            for (auto& group : record->groups) group.collapsed = false;
            ClearVisuals(*record);
            try { RefreshChips(record); } catch (...) {}
        }
    });
}

Inspectable ContextTarget(c::TabView const& tab, c::MenuFlyout const& menu) {
    auto target = menu.Target();
    if (!target) return nullptr;
    auto node = target.as<x::DependencyObject>();
    c::TabViewItem clicked{nullptr};
    for (unsigned depth = 0; node && depth < 32; ++depth) {
        clicked = node.try_as<c::TabViewItem>();
        if (clicked) break;
        node = x::Media::VisualTreeHelper::GetParent(node);
    }
    if (!clicked || clicked.ContextFlyout() != menu.as<c::Primitives::FlyoutBase>()) return nullptr;
    Inspectable found{nullptr};
    VisitNativeItems(tab, [&](Inspectable const& item) {
        if (!found && tab.ContainerFromItem(item).try_as<c::TabViewItem>() == clicked) found = item;
    });
    return found;
}

void ClearContextItems(ContextMenuRecord& hook, c::MenuFlyout const& menu) {
    auto items = menu.Items();
    for (auto const& weak : hook.inserted) {
        if (auto item = weak.get()) {
            uint32_t index = 0;
            if (items.IndexOf(item, index)) items.RemoveAt(index);
        }
    }
    hook.inserted.clear();
}

void BuildTabContext(std::shared_ptr<HeaderRecord> const& record,
                     ContextMenuRecord& hook, c::MenuFlyout const& menu) {
    ClearContextItems(hook, menu);
    auto tab = record->tab.get();
    if (!GroupsActive() || !tab) return;
    auto clicked = ContextTarget(tab, menu);
    if (!clicked) {
        ETG_LOG(L"ETG context: exact target unavailable; skipped");
        return;
    }
    PruneGroups(*record, tab);
    auto target = winrt::make_weak(clicked);
    uint64_t currentGroup = 0;
    for (auto const& group : record->groups)
        if (HasMember(group, clicked)) { currentGroup = group.id; break; }

    auto append = [&](c::MenuFlyoutItemBase const& item) {
        hook.inserted.push_back(winrt::make_weak(item));
        menu.Items().Append(item);
    };
    c::MenuFlyoutSubItem submenu;
    submenu.Text(currentGroup ? L"Move tab to group" : L"Add tab to group");
    auto children = submenu.Items();
    children.Append(ActionItem(L"New group", record, [target](auto const& state) {
        if (auto item = target.get()) QueueEdit(state, 0, item);
    }));
    if (!record->groups.empty()) children.Append(c::MenuFlyoutSeparator());
    for (auto const& group : record->groups) {
        const auto id = group.id;
        auto entry = ActionItem(group.name, record, [id, target](auto const& state) {
            auto t = state->tab.get();
            auto item = target.get();
            if (t && ItemPresent(t, item)) Assign(*state, id, item);
        }, id != currentGroup);
        entry.Icon(ColorIcon(group.color));
        children.Append(entry);
    }
    append(c::MenuFlyoutSeparator());
    append(submenu);
    if (currentGroup) {
        append(ActionItem(L"Remove tab from group", record,
            [target, currentGroup](auto const& state) {
                auto tab = state->tab.get();
                auto item = target.get();
                auto group = FindGroup(*state, currentGroup);
                if (tab && ItemPresent(tab, item) && group && HasMember(*group, item))
                    Unassign(*state, item);
            }));
    }
    ETG_LOG(L"ETG context: built menu for exact native tab");
}

void RefreshContextMenus(std::shared_ptr<HeaderRecord> const& record) {
    if (!GroupsActive() || !record->button.get()) return;
    auto tab = record->tab.get();
    if (!tab) return;
    auto& hooks = record->contextMenus;
    hooks.erase(std::remove_if(hooks.begin(), hooks.end(),
        [](auto const& hook) { return !hook->menu.get(); }), hooks.end());
    VisitNativeItems(tab, [&](Inspectable const& item) {
        auto container = tab.ContainerFromItem(item).try_as<c::TabViewItem>();
        if (!container) return;
        auto menu = container.ContextFlyout().try_as<c::MenuFlyout>();
        if (!menu) return;
        for (auto const& hook : hooks) if (hook->menu.get() == menu) return;

        auto hook = std::make_shared<ContextMenuRecord>();
        hook->menu = winrt::make_weak(menu);
        std::weak_ptr<HeaderRecord> weak = record;
        std::weak_ptr<ContextMenuRecord> weakHook = hook;
        hooks.push_back(hook);
        try {
            hook->opening = menu.Opening([weak, weakHook](Inspectable const& sender, Inspectable const&) {
                if (!GroupsActive()) return;
                try {
                    auto state = weak.lock();
                    auto context = weakHook.lock();
                    if (state && context) BuildTabContext(state, *context, sender.as<c::MenuFlyout>());
                } catch (...) {
                    ETG_LOG(L"ETG context: opening failed 0x%08X", unsigned(winrt::to_hresult()));
                }
            });
        } catch (...) {
            hooks.pop_back();
            throw;
        }
        ETG_LOG(L"ETG context: hooked native tab menu");
    });
}

void ScheduleContextRefresh(IXamlDiagnostics* diagnostics, InstanceHandle handle) {
    if (!diagnostics || !GroupsActive()) return;
    Inspectable element{nullptr};
    if (FAILED(diagnostics->GetIInspectableFromHandle(
        handle, reinterpret_cast<::IInspectable**>(winrt::put_abi(element)))) || !element) return;
    auto container = element.try_as<c::TabViewItem>();
    if (!container) return;
    auto queue = container.DispatcherQueue();
    if (!queue || !queue.HasThreadAccess()) return;
    // Resolve after the callback so the container and its bindings can settle.
    queue.TryEnqueue([queue]() noexcept {
        try {
            if (!GroupsActive()) return;
            std::vector<std::shared_ptr<HeaderRecord>> records;
            {
                std::lock_guard<std::mutex> lock(g_headersLock);
                records = g_headers;
            }
            for (auto const& record : records)
                if (record->queue == queue) {
                    RefreshContextMenus(record);
                    ScheduleVisualRefresh(record);
                }
        } catch (...) {
            ETG_LOG(L"ETG context: refresh failed 0x%08X", unsigned(winrt::to_hresult()));
        }
    });
}

void RemoveContextMenus(HeaderRecord& record) noexcept {
    for (auto const& hook : record.contextMenus) {
        try {
            if (auto menu = hook->menu.get()) {
                menu.Opening(hook->opening);
                ClearContextItems(*hook, menu);
            }
        } catch (...) {}
    }
    record.contextMenus.clear();
}

void ScheduleHeader(IXamlDiagnostics* diagnostics, InstanceHandle handle) {
    if (!diagnostics || g_stopping.load() || g_detached.load()) return;
    Inspectable element{nullptr};
    HRESULT hr = diagnostics->GetIInspectableFromHandle(
        handle, reinterpret_cast<::IInspectable**>(winrt::put_abi(element)));
    if (FAILED(hr) || !element) {
        ETG_LOG(L"ETG header: resolve failed 0x%08X", unsigned(hr));
        return;
    }
    auto tab = element.try_as<c::TabView>();
    if (!tab) return;
    auto queue = tab.DispatcherQueue();
    if (!queue || !queue.HasThreadAccess()) {
        ETG_LOG(L"ETG header: wrong UI thread; skipped");
        return;
    }
    auto record = std::make_shared<HeaderRecord>();
    record->tab = winrt::make_weak(tab);
    record->queue = queue;
    {
        std::lock_guard<std::mutex> lock(g_headersLock);
        if (g_stopping.load() || g_detached.load()) return;
        g_headers.push_back(record);
    }
    // Do not mutate the visual tree inside the diagnostics callback.
    if (!queue.TryEnqueue([record, handle]() noexcept {
        try {
            if (g_stopping.load() || g_detached.load()) return;
            auto target = record->tab.get();
            if (!target || target.Name() != L"TabView" || !target.XamlRoot()) return;
            const auto property = c::TabView::TabStripHeaderProperty();
            if (target.TabStripHeader() ||
                target.ReadLocalValue(property) != x::DependencyProperty::UnsetValue()) {
                ETG_LOG(L"ETG header: already occupied; skipped");
                return;
            }
            auto button = x::Markup::XamlReader::Load(kGroupsXaml).as<c::DropDownButton>();
            record->button = winrt::make_weak(button);
            ConnectGroupsMenu(record, button);
            // Only use the verified native header slot. Limit the chips' width
            // so the Explorer tab strip still has space, even in small windows.
            c::StackPanel header;
            header.Orientation(c::Orientation::Horizontal);
            header.VerticalAlignment(x::VerticalAlignment::Center);
            header.Spacing(3);
            c::ScrollViewer scroll;
            scroll.MaxWidth(260);
            scroll.Height(32);
            scroll.VerticalScrollMode(c::ScrollMode::Disabled);
            scroll.VerticalScrollBarVisibility(c::ScrollBarVisibility::Disabled);
            scroll.HorizontalScrollMode(c::ScrollMode::Enabled);
            scroll.HorizontalScrollBarVisibility(c::ScrollBarVisibility::Hidden);
            scroll.Visibility(x::Visibility::Collapsed);
            c::StackPanel chips;
            chips.Orientation(c::Orientation::Horizontal);
            chips.VerticalAlignment(x::VerticalAlignment::Center);
            chips.Spacing(4);
            scroll.Content(chips);
            header.Children().Append(button);
            std::weak_ptr<HeaderRecord> weakScroll = record;
            auto makeNav = [&](int direction) {
                c::Button nav;
                nav.Width(28);
                nav.Height(28);
                nav.Padding(x::Thickness{0,0,0,0});
                nav.Content(winrt::box_value(winrt::hstring(direction < 0 ? L"‹" : L"›")));
                auto title = winrt::hstring(direction < 0 ? L"Scroll tabs left" : L"Scroll tabs right");
                x::Automation::AutomationProperties::SetName(nav,title);
                c::ToolTipService::SetToolTip(nav,winrt::box_value(title));
                nav.Visibility(x::Visibility::Collapsed);
                nav.Click([weakScroll,direction](auto const&,auto const&) {
                    if (auto state = weakScroll.lock()) ScrollNativeTabs(state,direction);
                });
                header.Children().Append(nav);
                return nav;
            };
            auto back = makeNav(-1);
            auto next = makeNav(1);
            record->scrollBack = winrt::make_weak(back);
            record->scrollForward = winrt::make_weak(next);
            header.Children().Append(scroll);
            record->header = winrt::make_weak(header);
            record->chips = winrt::make_weak(chips);
            record->chipScroll = winrt::make_weak(scroll);
            target.TabStripHeader(header);
            ++g_installed;
            std::weak_ptr<HeaderRecord> weak = record;
            try {
                record->selectionToken = target.SelectionChanged([weak](auto const&, auto const&) {
                    try { if (auto state = weak.lock()) ScheduleVisualRefresh(state); } catch (...) {}
                });
                record->selectionRegistered = true;
                record->itemsToken = target.TabItemsChanged([weak](auto const&, auto const& args) {
                    try { if (auto state = weak.lock()) {
                        if (state->nativeAutoBusy) {
                            ++state->nativeAutoChanges;
                            using Change = winrt::Windows::Foundation::Collections::CollectionChange;
                            auto change = args.CollectionChange();
                            auto index = args.Index();
                            state->nativeAutoEventsMatch &= state->nativeAutoChanges == 1 ?
                                change == Change::ItemRemoved && index == state->nativeAutoFrom :
                                state->nativeAutoChanges == 2 &&
                                change == Change::ItemInserted && index == state->nativeAutoTo;
                            ETG_LOG(L"ETG auto: item-event kind=%d index=%u",
                                int(change),index);
                        }
                        if (state->nativeOrderProbe) ++state->nativeDragChanges;
                        ScheduleVisualRefresh(state);
                    }} catch (...) {}
                });
                record->itemsRegistered = true;
            } catch (...) {
                ETG_LOG(L"ETG visual: native tab event registration failed 0x%08X", unsigned(winrt::to_hresult()));
            }
            // Observe native drags and classify only confirmed same-window moves.
            // Never change Explorer's payload, handled status or drop acceptance.
            try {
                record->nativeDragStart = target.TabDragStarting([weak](auto const&, auto const& args) {
                    try {
                        auto state = weak.lock();
                        if (!GroupsActive() || !state || state->nativeAutoBusy || state->groupBatchBusy ||
                            state->dragGroup || !state->nativeDragCompleteRegistered) return;
                        if (auto tab = state->tab.get()) {
                            if(!state->nativeAutoExpected.empty() || state->nativeOrderProbeReady) {
                                auto visuals=SnapshotTabs(*state,tab);
                                VerifyAutoOrder(*state,tab,visuals,true);
                                ApplyNativeDragMembership(*state,visuals);
                                LogNativeOrderAfter(*state,visuals);
                            }
                            CaptureNativeOrder(*state,tab,args.Item());
                        }
                        ETG_LOG(L"ETG native drag: starting item=%d", int(bool(args.Item())));
                    } catch (...) {}
                });
                record->nativeDragStartRegistered = true;
                record->nativeDragComplete = target.TabDragCompleted([weak](auto const&, auto const& args) {
                    auto state=weak.lock();
                    if(!state) return;
                    const bool captured=state->nativeOrderProbe;
                    // Always release the active-drag guard even if event args
                    // or a weak reference are no longer accessible.
                    state->nativeOrderProbe=false;
                    state->nativeOrderProbeReady=state->nativeOrderProbeReady || captured;
                    state->nativeDragAccepted=false;
                    try {
                        if(GroupsActive()) {
                            auto result=args.DropResult();
                            auto item=args.Item();
                            state->nativeDragAccepted=captured && !state->nativeDragLeftWindow && item &&
                                result==winrt::Windows::ApplicationModel::DataTransfer::DataPackageOperation::Move &&
                                state->nativeDraggedItem.get()==item;
                            ETG_LOG(L"ETG native drag: completed result=%d item=%d",int(result),int(bool(item)));
                        }
                    } catch (...) {}
                    try {ScheduleVisualRefresh(state);} catch (...) {}
                });
                record->nativeDragCompleteRegistered = true;
                record->nativeDragOutside = target.TabDroppedOutside([weak](auto const&, auto const&) {
                    try {
                        if(auto state=weak.lock()) {
                            state->nativeDragLeftWindow=true;
                            state->nativeDragAccepted=false;
                            state->nativeOrderProbeReady=state->nativeOrderProbeReady || state->nativeOrderProbe;
                            state->nativeOrderProbe=false;
                            if(GroupsActive()) {
                                ETG_LOG(L"ETG native drag: outside");
                                ScheduleVisualRefresh(state);
                            }
                        }
                    } catch (...) {}
                });
                record->nativeDragOutsideRegistered = true;
            } catch (...) {
                ETG_LOG(L"ETG native drag: event registration failed 0x%08X", unsigned(winrt::to_hresult()));
            }
            ScheduleVisualRefresh(record);
            try { RefreshContextMenus(record); } catch (...) {
                ETG_LOG(L"ETG context: initial refresh failed 0x%08X", unsigned(winrt::to_hresult()));
            }
            ETG_LOG(L"ETG header: installed handle=%llu thread=%lu",
                static_cast<unsigned long long>(handle), GetCurrentThreadId());
        } catch (...) {
            ETG_LOG(L"ETG header: install failed 0x%08X", unsigned(winrt::to_hresult()));
        }
    })) {
        ETG_LOG(L"ETG header: dispatcher rejected install");
    }
}

void RemoveHeaders() noexcept {
    // Swap rather than retain records for closed windows after disable.
    std::vector<std::shared_ptr<HeaderRecord>> records;
    {
        std::lock_guard<std::mutex> lock(g_headersLock);
        records.swap(g_headers);
    }
    // Stop/Detach prevents pending installation jobs from making further changes.
    for (auto const& record : records) {
        // Close the independent native dialog even if its modal loop is running.
        if (auto dialog = record->dialog.load()) PostMessageW(dialog, kCancelDialog, 0, 0);
        try {
            record->queue.TryEnqueue([record]() noexcept {
                try {
                    auto tab = record->tab.get();
                    auto button = record->button.get();
                    if (auto dialog = record->dialog.load()) PostMessageW(dialog, kCancelDialog, 0, 0);
                    if (button && record->openingRegistered) {
                        try {
                            auto menu = button.Flyout().as<c::MenuFlyout>();
                            menu.Opening(record->openingToken);
                            menu.Hide();
                            menu.Items().Clear();
                        } catch (...) {}
                        record->openingRegistered = false;
                    }
                    if (tab && record->selectionRegistered) {
                        try { tab.SelectionChanged(record->selectionToken); } catch (...) {}
                    }
                    if (tab && record->itemsRegistered) {
                        try { tab.TabItemsChanged(record->itemsToken); } catch (...) {}
                    }
                    if (tab && record->nativeDragStartRegistered)
                        try { tab.TabDragStarting(record->nativeDragStart); } catch (...) {}
                    if (tab && record->nativeDragCompleteRegistered)
                        try { tab.TabDragCompleted(record->nativeDragComplete); } catch (...) {}
                    if (tab && record->nativeDragOutsideRegistered)
                        try { tab.TabDroppedOutside(record->nativeDragOutside); } catch (...) {}
                    ResetGroupDrag(*record);
                    RemoveInlineHost(*record);
                    record->chipVisuals.clear();
                    ClearChipMenus(*record);
                    ClearVisuals(*record);
                    RemoveContextMenus(*record);
                    record->memberTitles.clear();
                    record->groups.clear();
                    auto header = record->header.get();
                    if (tab && header && tab.TabStripHeader() == header.as<Inspectable>()) {
                        tab.ClearValue(c::TabView::TabStripHeaderProperty());
                        ++g_removed;
                    }
                } catch (...) {}
            });
        } catch (...) {}
    }
    // The DLL is pinned for this preview so late UI cleanup remains safe.
    // Closed windows may already have disposed of their dispatcher/controls.
    for (int i = 0; i < 30 && g_removed.load() < g_installed.load(); ++i)
        Sleep(50);
}

struct Watcher : winrt::implements<Watcher, IVisualTreeServiceCallback2, winrt::non_agile> {
    winrt::com_ptr<IXamlDiagnostics> diagnostics;
    explicit Watcher(winrt::com_ptr<IXamlDiagnostics> value) : diagnostics(std::move(value)) {}
    std::mutex observedLock;
    std::unordered_map<InstanceHandle, const wchar_t*> observed;
    HRESULT STDMETHODCALLTYPE OnVisualTreeChange(
        ParentChildRelation relation, VisualElement element,
        VisualMutationType mutation) noexcept override try {
        if (g_stopping.load() || g_detached.load()) return S_OK;
        const wchar_t* type = element.Type ? element.Type : L"";
        const wchar_t* label = nullptr;
        if (std::wcscmp(type, L"FileExplorerExtensions.FileExplorerTabControl") == 0)
            label = L"ExplorerTabControl";
        else if (std::wcscmp(type, L"Microsoft.UI.Xaml.Controls.TabView") == 0)
            label = L"TabView";
        else if (std::wcscmp(type, L"Microsoft.UI.Xaml.Controls.TabViewItem") == 0)
            label = L"TabViewItem";
        bool explorerTabView = false;
        {
            std::lock_guard<std::mutex> lock(observedLock);
            if (mutation == Add && label && std::wcscmp(label, L"TabView") == 0) {
                auto parent = observed.find(relation.Parent);
                explorerTabView = parent != observed.end() &&
                    std::wcscmp(parent->second, L"ExplorerTabControl") == 0;
            }
            if (mutation == Add && label) observed[element.Handle] = label;
            if (mutation == Remove) {
                auto it = observed.find(element.Handle);
                if (it != observed.end()) {
                    label = it->second;
                    observed.erase(it);
                }
            }
        }
        if (label && (mutation == Add || mutation == Remove)) {
            ETG_LOG(L"ETG XAML: %ls %ls handle=%llu parent=%llu thread=%lu",
                    mutation == Add ? L"ADD" : L"REMOVE", label,
                    static_cast<unsigned long long>(element.Handle),
                    static_cast<unsigned long long>(relation.Parent),
                    GetCurrentThreadId());
        }
        // Read-only discovery for the optional future command-bar placement.
        if (mutation == Add && (std::wcscmp(type, L"Microsoft.UI.Xaml.Controls.CommandBar") == 0 ||
            (std::wcsstr(type, L"FileExplorerExtensions.") && std::wcsstr(type, L"CommandBar")))) {
            Inspectable command{nullptr};
            if (SUCCEEDED(diagnostics->GetIInspectableFromHandle(element.Handle,
                reinterpret_cast<::IInspectable**>(winrt::put_abi(command)))) && command) {
                auto framework = command.try_as<x::FrameworkElement>();
                if (framework)
                    ETG_LOG(L"ETG commandbar: type=%ls name=%ls thread=%lu", type,
                        framework.Name().c_str(), GetCurrentThreadId());
            }
        }
        if (explorerTabView) ScheduleHeader(diagnostics.get(), element.Handle);
        if (mutation == Add && label && std::wcscmp(label, L"TabViewItem") == 0)
            ScheduleContextRefresh(diagnostics.get(), element.Handle);
        return S_OK;
    } catch (...) {
        ETG_LOG(L"ETG header: callback failed 0x%08X", unsigned(winrt::to_hresult()));
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE OnElementStateChanged(
        InstanceHandle, VisualElementState, LPCWSTR) noexcept override {
        return S_OK;
    }
};

struct Tap : winrt::implements<Tap, IObjectWithSite, winrt::non_agile> {
    winrt::com_ptr<IUnknown> site;
    std::mutex siteLock;

    HRESULT STDMETHODCALLTYPE SetSite(IUnknown* value) noexcept override {
        try {
            if (!value) {
                g_detached.store(true);
                {
                    std::lock_guard<std::mutex> lock(siteLock);
                    site = nullptr;
                }
                ETG_LOG(L"ETG XAML: site detached");
                return S_OK;
            }
            if (g_stopping.load()) return E_ABORT;
            winrt::com_ptr<IVisualTreeService3> service;
            HRESULT hr = value->QueryInterface(IID_PPV_ARGS(service.put()));
            if (FAILED(hr)) {
                ETG_LOG(L"ETG XAML: query service failed 0x%08X", unsigned(hr));
                return hr;
            }
            {
                std::lock_guard<std::mutex> lock(siteLock);
                site.copy_from(value);
            }
            {
                std::lock_guard<std::mutex> lock(g_serviceLock);
                if (g_stopping.load()) return E_ABORT;
                if (g_service) return E_UNEXPECTED;
                g_service = std::move(service);
            }
            ETG_LOG(L"ETG XAML: diagnostics site received");
            return S_OK;
        } catch (...) {
            return winrt::to_hresult();
        }
    }

    HRESULT STDMETHODCALLTYPE GetSite(REFIID iid, void** result) noexcept override {
        if (!result) return E_POINTER;
        *result = nullptr;
        std::lock_guard<std::mutex> lock(siteLock);
        return site ? site->QueryInterface(iid, result) : E_FAIL;
    }
};

struct Factory : winrt::implements<Factory, IClassFactory, winrt::non_agile> {
    HRESULT STDMETHODCALLTYPE CreateInstance(
        IUnknown* outer, REFIID iid, void** result) noexcept override {
        if (!result) return E_POINTER;
        *result = nullptr;
        if (outer) return CLASS_E_NOAGGREGATION;
        if (g_stopping.load()) return E_ABORT;
        try {
            auto tap = winrt::make<Tap>();
            return tap.as(iid, result);
        } catch (...) {
            return winrt::to_hresult();
        }
    }
    HRESULT STDMETHODCALLTYPE LockServer(BOOL) noexcept override { return S_OK; }
};

HRESULT Attach() {
    HMODULE self = nullptr;
    // The diagnostic runtime can retain TAP/COM callbacks beyond mod disable.
    // In this test-only build, pin the code until Explorer exits.
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                              GET_MODULE_HANDLE_EX_FLAG_PIN,
                          reinterpret_cast<LPCWSTR>(&Attach), &self))
        return HRESULT_FROM_WIN32(GetLastError());

    wchar_t path[32768]{};
    DWORD length = GetModuleFileNameW(self, path, ARRAYSIZE(path));
    if (!length || length >= ARRAYSIZE(path)) return E_FAIL;

    HMODULE udk = GetModuleHandleW(L"Microsoft.Internal.FrameworkUdk.dll");
    if (!udk) return HRESULT_FROM_WIN32(ERROR_MOD_NOT_FOUND);
    using InitFn = decltype(&InitializeXamlDiagnosticsEx);
    auto init = reinterpret_cast<InitFn>(GetProcAddress(udk, "InitializeXamlDiagnosticsEx"));
    if (!init) return HRESULT_FROM_WIN32(ERROR_PROC_NOT_FOUND);

    HRESULT hr = HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
    for (unsigned n = 1; n <= 256 && !g_stopping.load(); ++n) {
        auto endpoint = std::wstring(L"WinUIVisualDiagConnection") + std::to_wstring(n);
        // The WinUI 3 export expects an empty third argument.
        hr = init(endpoint.c_str(), GetCurrentProcessId(), L"", path, kTap, nullptr);
        if (hr != HRESULT_FROM_WIN32(ERROR_NOT_FOUND)) {
            ETG_LOG(L"ETG XAML: endpoint=%u result=0x%08X", n, unsigned(hr));
            return hr;
        }
    }
    return hr;
}

DWORD WINAPI Worker(void*) noexcept {
    HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(com)) {
        ETG_LOG(L"ETG XAML: COM init failed 0x%08X", unsigned(com));
        return 0;
    }
    try {
        while (!g_stopping.load()) {
            if (HasVisibleExplorer() &&
                GetModuleHandleW(L"Microsoft.UI.Xaml.dll") &&
                GetModuleHandleW(L"Microsoft.Internal.FrameworkUdk.dll")) break;
            if (WaitForSingleObject(g_stop, 500) != WAIT_TIMEOUT) break;
        }
        if (!g_stopping.load()) {
            HRESULT hr = Attach();
            ETG_LOG(L"ETG XAML: attach result=0x%08X", unsigned(hr));
            if (SUCCEEDED(hr)) {
                winrt::com_ptr<IVisualTreeService3> service;
                // SetSite may occur slightly after initialization returns.
                for (unsigned attempt = 0; attempt < 40 && !g_stopping.load(); ++attempt) {
                    {
                        std::lock_guard<std::mutex> lock(g_serviceLock);
                        service = g_service;
                    }
                    if (service || g_detached.load()) break;
                    if (WaitForSingleObject(g_stop, 250) != WAIT_TIMEOUT) break;
                }
                if (service && !g_stopping.load() && !g_detached.load()) {
                    auto watcher = winrt::make_self<Watcher>(service.as<IXamlDiagnostics>());
                    auto callback = watcher.as<IVisualTreeServiceCallback2>();
                    // Advise off the XAML UI thread: the service may dispatch
                    // synchronously to that thread while enumerating the tree.
                    hr = service->AdviseVisualTreeChange(callback.get());
                    ETG_LOG(L"ETG XAML: subscribe result=0x%08X", unsigned(hr));
                    if (SUCCEEDED(hr)) {
                        g_advised.store(true);
                        while (!g_detached.load() &&
                               WaitForSingleObject(g_stop, 500) == WAIT_TIMEOUT) {}
                        g_cleanup.store(service->UnadviseVisualTreeChange(callback.get()));
                    }
                } else if (!g_stopping.load()) {
                    ETG_LOG(L"ETG XAML: diagnostics service not received");
                }
            }
        }
    } catch (...) {
        ETG_LOG(L"ETG XAML: worker exception 0x%08X", unsigned(winrt::to_hresult()));
    }
    g_detached.store(true);
    RemoveHeaders();
    // Release the service outside the lock to avoid reentrant COM deadlocks.
    winrt::com_ptr<IVisualTreeService3> release;
    {
        std::lock_guard<std::mutex> lock(g_serviceLock);
        release = std::move(g_service);
    }
    release = nullptr;
    CoUninitialize();
    return 0;
}
} // namespace

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdll-attribute-on-redeclaration"
extern "C" __declspec(dllexport) HRESULT WINAPI DllGetClassObject(
    REFCLSID clsid, REFIID iid, void** result) {
    if (!result) return E_POINTER;
    *result = nullptr;
    if (!IsEqualCLSID(clsid, kTap)) return CLASS_E_CLASSNOTAVAILABLE;
    if (g_stopping.load()) return E_ABORT;
    try {
        auto factory = winrt::make<Factory>();
        return factory.as(iid, result);
    } catch (...) {
        return winrt::to_hresult();
    }
}

// The experimental diagnostics DLL is deliberately retained until process exit.
extern "C" __declspec(dllexport) HRESULT WINAPI DllCanUnloadNow() { return S_FALSE; }
#pragma clang diagnostic pop

BOOL Wh_ModInit() {
    Wh_Log(L"ETG Stage 5C v0.6.2: initialized in pid=%lu", GetCurrentProcessId());
    return TRUE;
}

void Wh_ModAfterInit() {
    g_stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!g_stop) {
        Wh_Log(L"ETG: event creation failed %lu", GetLastError());
        return;
    }
    g_worker = CreateThread(nullptr, 0, Worker, nullptr, 0, nullptr);
    if (!g_worker) {
        Wh_Log(L"ETG: worker creation failed %lu", GetLastError());
        CloseHandle(g_stop);
        g_stop = nullptr;
    }
}

void Wh_ModUninit() {
    {
        std::lock_guard<std::mutex> lock(g_logLock);
        g_stopping.store(true);
    }
    if (g_worker) {
        SetEvent(g_stop);
        if (WaitForSingleObject(g_worker, 5000) != WAIT_OBJECT_0) {
            // Leave the stop event valid for the pinned worker.
            Wh_Log(L"ETG: cleanup timed out; restart Explorer before retesting");
            return;
        }
        CloseHandle(g_worker);
        g_worker = nullptr;
    }
    if (g_stop) {
        CloseHandle(g_stop);
        g_stop = nullptr;
    }
    Wh_Log(L"ETG Stage 5C v0.6.2: stopped; subscribed=%d unadvise=0x%08X installed=%u cleared=%u",
           int(g_advised.load()), unsigned(g_cleanup.load()), g_installed.load(), g_removed.load());
}
