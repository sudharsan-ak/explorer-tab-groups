// ==WindhawkMod==
// @id              explorer-tab-groups
// @name            Explorer Tab Groups
// @description     Stage 3: create and manage named tab groups
// @version         0.3.1
// @author          sudharsan-ak
// @github          https://github.com/sudharsan-ak/explorer-tab-groups
// @include         explorer.exe
// @architecture    x86-64
// @compilerOptions -lole32 -lruntimeobject -loleaut32
// ==/WindhawkMod==

// ==WindhawkModReadme==
/*
# Explorer Tab Groups - Stage 3

Experimental in-memory tab grouping. Disable other XAML diagnostics consumers
(including UWPSpy and File Explorer Styler) before testing.
Adds a native Groups dropdown to the existing Explorer tab strip.
Create named, colored groups and assign the active tab from the Groups menu.
Group membership is window-local and is not persisted or rendered inline yet.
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
#include <winrt/Microsoft.UI.Dispatching.h>
#include <winrt/Microsoft.UI.Xaml.Controls.h>
#include <winrt/Microsoft.UI.Xaml.Controls.Primitives.h>
#include <winrt/Microsoft.UI.Xaml.Markup.h>
#include <winrt/Microsoft.UI.Xaml.Media.h>
#include <winrt/Microsoft.UI.Xaml.Automation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.UI.h>
#include <algorithm>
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
};

struct HeaderRecord {
    winrt::weak_ref<c::TabView> tab;
    winrt::weak_ref<c::DropDownButton> button;
    d::DispatcherQueue queue{nullptr};
    std::vector<Group> groups;
    uint64_t nextGroupId = 1;
    winrt::weak_ref<c::ContentDialog> dialog;
    winrt::event_token openingToken{};
    bool openingRegistered = false;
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

bool Assign(HeaderRecord& record, uint64_t id, Inspectable const& item) {
    auto group = FindGroup(record, id);
    if (!group || !item) return false;
    if (HasMember(*group, item)) return true;
    // Create the weak reference before touching existing membership.
    auto weak = winrt::make_weak(item);
    if (!weak.get()) return false;
    group->members.push_back(weak);
    for (auto& other : record.groups) if (other.id != id) {
        other.members.erase(std::remove_if(other.members.begin(), other.members.end(),
            [&](auto const& member) { return member.get() == item; }), other.members.end());
    }
    ETG_LOG(L"ETG groups: assigned tab to group=%llu", static_cast<unsigned long long>(id));
    return true;
}

std::wstring MemberName(c::TabView const& tab, Inspectable const& item) {
    try {
        auto container = tab.ContainerFromItem(item);
        if (container) {
            auto name = x::Automation::AutomationProperties::GetName(container);
            if (!name.empty()) return std::wstring(name.c_str());
            auto nativeTab = container.try_as<c::TabViewItem>();
            if (nativeTab) {
                auto title = winrt::unbox_value_or<winrt::hstring>(nativeTab.Header(), winrt::hstring{});
                if (!title.empty()) return std::wstring(title.c_str());
            }
        }
    } catch (...) {}
    return L"Explorer tab";
}

c::FontIcon ColorIcon(unsigned color) {
    auto const& rgb = kColors[color % ARRAYSIZE(kColors)];
    c::FontIcon icon;
    icon.Glyph(L"\u25CF");
    icon.FontSize(14);
    icon.Foreground(x::Media::SolidColorBrush(winrt::Windows::UI::Color{255, rgb.r, rgb.g, rgb.b}));
    return icon;
}

winrt::fire_and_forget EditGroup(std::shared_ptr<HeaderRecord> record, uint64_t id) {
    try {
        if (!GroupsActive() || record->dialog.get()) co_return;
        auto tab = record->tab.get();
        if (!tab || !tab.XamlRoot()) co_return;
        auto existing = id ? FindGroup(*record, id) : nullptr;
        if (id && !existing) co_return;
        auto selected = tab.SelectedItem();
        if (!id && !selected) co_return;
        winrt::weak_ref<Inspectable> selectedWeak;
        if (!id) selectedWeak = winrt::make_weak(selected);
        selected = nullptr;

        c::ContentDialog dialog;
        dialog.XamlRoot(tab.XamlRoot());
        dialog.Title(winrt::box_value(winrt::hstring(id ? L"Edit group" : L"Create group")));
        dialog.PrimaryButtonText(id ? L"Save" : L"Create");
        dialog.CloseButtonText(L"Cancel");
        dialog.DefaultButton(c::ContentDialogButton::Primary);

        c::StackPanel panel;
        panel.Spacing(12);
        c::TextBox name;
        name.Header(winrt::box_value(winrt::hstring(L"Group name")));
        name.MaxLength(48);
        name.Text(winrt::hstring(existing ? existing->name :
            L"Group " + std::to_wstring(record->nextGroupId)));
        c::ComboBox color;
        color.Header(winrt::box_value(winrt::hstring(L"Color")));
        color.HorizontalAlignment(x::HorizontalAlignment::Stretch);
        for (auto const& rgb : kColors) color.Items().Append(winrt::box_value(winrt::hstring(rgb.name)));
        color.SelectedIndex(existing ? static_cast<int>(existing->color) : 0);
        panel.Children().Append(name);
        panel.Children().Append(color);
        dialog.Content(panel);
        record->dialog = winrt::make_weak(dialog);
        auto weakDialog = winrt::make_weak(dialog);
        name.TextChanged([weakDialog](Inspectable const& sender, c::TextChangedEventArgs const&) {
            try {
                if (auto dlg = weakDialog.get())
                    dlg.IsPrimaryButtonEnabled(!TrimName(std::wstring(sender.as<c::TextBox>().Text().c_str())).empty());
            } catch (...) {}
        });
        auto result = co_await dialog.ShowAsync();
        record->dialog = winrt::weak_ref<c::ContentDialog>{};
        if (!GroupsActive() || result != c::ContentDialogResult::Primary) co_return;
        auto title = TrimName(std::wstring(name.Text().c_str()));
        int index = color.SelectedIndex();
        if (title.empty() || index < 0 || index >= int(ARRAYSIZE(kColors))) co_return;
        if (id) {
            if (auto group = FindGroup(*record, id)) {
                group->name = std::move(title);
                group->color = unsigned(index);
            }
        } else {
            auto item = selectedWeak.get();
            if (!item || !ItemPresent(tab, item)) co_return;
            auto newId = record->nextGroupId++;
            record->groups.push_back(Group{newId, std::move(title), unsigned(index), {}});
            try {
                if (!Assign(*record, newId, item)) record->groups.pop_back();
                else ETG_LOG(L"ETG groups: created group=%llu", static_cast<unsigned long long>(newId));
            } catch (...) {
                record->groups.pop_back();
                throw;
            }
        }
    } catch (...) {
        record->dialog = winrt::weak_ref<c::ContentDialog>{};
        ETG_LOG(L"ETG groups: dialog failed 0x%08X", unsigned(winrt::to_hresult()));
    }
}

void QueueEdit(std::shared_ptr<HeaderRecord> const& record, uint64_t id) {
    record->queue.TryEnqueue([record, id]() { if (GroupsActive()) EditGroup(record, id); });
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
            if (auto state = weak.lock()) action(state);
        } catch (...) {
            ETG_LOG(L"ETG groups: action failed 0x%08X", unsigned(winrt::to_hresult()));
        }
    });
    return item;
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
        const auto id = group.id;
        const bool active = HasMember(group, selected);
        c::MenuFlyoutSubItem sub;
        auto title = group.name + L" (" + std::to_wstring(group.members.size()) + L")";
        if (active) title += L" \u2713";
        sub.Text(winrt::hstring(title));
        sub.Icon(ColorIcon(group.color));
        auto children = sub.Items();
        children.Append(ActionItem(active ? L"Remove current tab" : L"Add current tab", record,
            [id, active](auto const& state) {
                auto t = state->tab.get();
                if (!t) return;
                auto current = t.SelectedItem();
                if (!current) return;
                auto g = FindGroup(*state, id);
                if (!g) return;
                if (active) {
                    // Never remove membership from an unrelated group.
                    if (HasMember(*g, current)) Unassign(*state, current);
                } else Assign(*state, id, current);
            }, bool(selected)));
        children.Append(ActionItem(L"Rename / change color", record,
            [id](auto const& state) { QueueEdit(state, id); }));
        children.Append(ActionItem(L"Ungroup (keep tabs open)", record,
            [id](auto const& state) {
                auto& groups = state->groups;
                groups.erase(std::remove_if(groups.begin(), groups.end(),
                    [id](auto const& g) { return g.id == id; }), groups.end());
            }));
        if (!group.members.empty()) {
            children.Append(c::MenuFlyoutSeparator());
            for (auto const& member : group.members) {
                if (auto item = member.get()) {
                    c::MenuFlyoutItem entry;
                    entry.Text(winrt::hstring(MemberName(tab, item)));
                    entry.IsEnabled(false); // individual switching is a later stage
                    children.Append(entry);
                }
            }
        }
        items.Append(sub);
    }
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
            target.TabStripHeader(button);
            ++g_installed;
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
        try {
            record->queue.TryEnqueue([record]() noexcept {
                try {
                    auto tab = record->tab.get();
                    auto button = record->button.get();
                    try {
                        if (auto dialog = record->dialog.get()) dialog.Hide();
                    } catch (...) {}
                    if (button && record->openingRegistered) {
                        try {
                            auto menu = button.Flyout().as<c::MenuFlyout>();
                            menu.Opening(record->openingToken);
                            menu.Hide();
                            menu.Items().Clear();
                        } catch (...) {}
                        record->openingRegistered = false;
                    }
                    record->groups.clear();
                    if (tab && button && tab.TabStripHeader() == button.as<Inspectable>()) {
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
        if (explorerTabView) ScheduleHeader(diagnostics.get(), element.Handle);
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
    Wh_Log(L"ETG Stage 3: initialized in pid=%lu", GetCurrentProcessId());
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
    Wh_Log(L"ETG Stage 2: stopped; subscribed=%d unadvise=0x%08X installed=%u cleared=%u",
           int(g_advised.load()), unsigned(g_cleanup.load()), g_installed.load(), g_removed.load());
}
