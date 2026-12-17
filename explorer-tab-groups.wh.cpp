// ==WindhawkMod==
// @id              explorer-tab-groups
// @name            Explorer Tab Groups
// @description     Stage 6: persistent native Explorer tab groups
// @version         0.7.7
// @author          sudharsan-ak
// @github          https://github.com/sudharsan-ak/explorer-tab-groups
// @include         explorer.exe
// @architecture    x86-64
// @compilerOptions -lole32 -lruntimeobject -loleaut32 -lgdi32 -ladvapi32 -lshell32 -luuid -lshlwapi
// ==/WindhawkMod==

// ==WindhawkModReadme==
/*
# Explorer Tab Groups - Stage 6

Experimental persistent tab grouping. Disable other XAML diagnostics consumers
(including UWPSpy and File Explorer Styler) before testing.
Adds a native Groups command to the Explorer command bar, with the original
tab-strip button as a fallback. Group chips and scroll arrows stay in the tab strip.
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
Cross-window drags remain Explorer-owned. Group layouts are saved locally,
separately from Explorer Tab History, in %LOCALAPPDATA%\ExplorerTabGroups.
Group labels, membership and native order are saved immediately, even while
folder identities are being resolved. The saved layout records unresolved
tabs explicitly; a title alone is never used to reopen a folder.
Each saved group has its own durable identity. Existing v0.7.0/0.7.1
window layouts are split into separate saved groups without discarding folders.
A uniquely matching native window is restored automatically; no tabs are
opened on startup. If distinct folders share a tab title, automatic restore
can briefly select ambiguous tabs to verify their actual native folder
identities, then restore a visible selection before applying saved collapse states. Use Groups > Saved groups to restore one group or all
inactive saved groups, including into a window that already has groups.
Only ungrouped matching tabs are reused; existing groups and unrelated tabs
are left intact. Ungroup keeps tabs open and the saved group available;
Close group saves the complete group before closing its native member tabs;
the saved group can be restored from the command bar at any time.
Closing the last group creates a new ungrouped tab to keep Explorer open.
If location verification, saving, or a native close fails, remaining tabs
stay open and the saved group is retained.
Delete saved group permanently removes an inactive saved group.
Ambiguous duplicate/window matches are deferred.
The selected item stays visible, even when its saved group was collapsed.
Unresolved or unavailable folders are retained in the original saved layout.
Equal-width tabs reserve space for the inline group headers where the native
template allows it. Collapsed members do not consume the visible width budget.
When the native tab strip scrolls, arrow buttons in the Groups header allow
horizontal navigation; the Groups menu remains available.
Limit the native tab viewport as well as individual tab widths, reserving the
native add-tab column and a conservative caption-button gutter. Excess tabs
scroll instead of pushing the add-tab button into the window controls.
At least one visible tab is preserved. Stage 6 Windows validation is pending.
Test with disposable tabs and History disabled.
After disabling this test build, restart Explorer before retesting/upgrading.
*/
// ==/WindhawkModReadme==

#include <windhawk_api.h>
#include <windows.h>
#include <unknwn.h>
#include <ocidl.h>
#include <xamlom.h>
#include <exdisp.h>
#include <servprov.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <shlguid.h>
#include <shlwapi.h>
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
#include <winrt/Microsoft.UI.Xaml.Automation.Peers.h>
#include <winrt/Microsoft.UI.Xaml.Automation.Provider.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.UI.h>
#include <algorithm>
#include <utility>
#include <cmath>
#include <cstdint>
#include <climits>
#include <memory>
#include <vector>
#include <atomic>
#include <cwchar>
#include <mutex>
#include <string>
#include <unordered_map>
#include <iterator>

namespace {
constexpr CLSID kTap = {0x3d094277, 0x8fba, 0x4e3f,
                        {0xb9, 0x21, 0x08, 0x21, 0xcb, 0x61, 0xf2, 0xc8}};
HANDLE g_stop = nullptr;
HANDLE g_worker = nullptr;
HANDLE g_persistWorker = nullptr;
HANDLE g_storeWorker = nullptr;
HANDLE g_persistWake = nullptr;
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
    std::wstring savedId{};
    bool saveDirty=true, savePartial=false;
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

// Persist a window's ordered native locations separately from its live
// identities. Neither a window handle nor a display title is a disk key.
struct SavedGroup {
    uint64_t id = 0;
    std::wstring name;
    unsigned color = 0;
    bool collapsed = false;
};
struct SavedSlot {
    std::wstring location;
    uint64_t group = 0;
    std::wstring title{}; // display evidence only, NOT a reopen key
};
struct SavedLayout {
    std::wstring id;
    std::vector<SavedGroup> groups;
    std::vector<SavedSlot> tabs;
    std::wstring cohort{}; // exact-window context, not the group identity
};
constexpr size_t kMaxLayouts = 512, kMaxSavedTabs = 128, kMaxSavedGroups = 64;
constexpr size_t kMaxStoreBytes = 16*1024*1024, kMaxLocation = 32768;

bool SameLocation(std::wstring const& a, std::wstring const& b) {
    if (a.empty() || b.empty()) return false;
    return CompareStringOrdinal(a.c_str(),int(a.size()),b.c_str(),int(b.size()),TRUE)==CSTR_EQUAL;
}

bool ValidStoredText(std::wstring const& value,size_t maximum) {
    return !value.empty() && value.size()<=maximum &&
        std::all_of(value.begin(),value.end(),[](wchar_t c){return c!=0 && uint32_t(c)<=0xffff;});
}

bool ValidLayout(SavedLayout const& value) {
    if (!ValidStoredText(value.id,64) || (!value.cohort.empty()&&!ValidStoredText(value.cohort,64)) || value.groups.empty() ||
        value.groups.size()>kMaxSavedGroups || value.tabs.empty() ||
        value.tabs.size()>kMaxSavedTabs) return false;
    std::vector<uint64_t> ids;
    for (auto const& group : value.groups) {
        if (!group.id || group.id>1000000000 || !ValidStoredText(group.name,48) || group.color>=8 ||
            std::find(ids.begin(),ids.end(),group.id)!=ids.end()) return false;
        ids.push_back(group.id);
    }
    for (auto const& tab : value.tabs)
        if ((!tab.location.empty() && !ValidStoredText(tab.location,kMaxLocation)) ||
            (!tab.title.empty() && !ValidStoredText(tab.title,kMaxLocation)) ||
            (tab.location.empty() && tab.title.empty()) ||
            (tab.group && std::find(ids.begin(),ids.end(),tab.group)==ids.end())) return false;
    return true;
}

bool SameLayout(SavedLayout const& a, SavedLayout const& b) {
    if (a.id!=b.id || a.cohort!=b.cohort || a.groups.size()!=b.groups.size() || a.tabs.size()!=b.tabs.size()) return false;
    for (size_t i=0;i<a.groups.size();++i) {
        auto const& x=a.groups[i]; auto const& y=b.groups[i];
        if (x.id!=y.id || x.name!=y.name || x.color!=y.color || x.collapsed!=y.collapsed) return false;
    }
    for (size_t i=0;i<a.tabs.size();++i)
        if (a.tabs[i].group!=b.tabs[i].group || a.tabs[i].title!=b.tabs[i].title ||
            (a.tabs[i].location!=b.tabs[i].location && !SameLocation(a.tabs[i].location,b.tabs[i].location))) return false;
    return true;
}

// Versioned, length-prefixed local file. Explicit little-endian code units
// avoid ABI/padding dependence and allow tabs, Unicode and long paths.
struct LayoutWriter {
    std::vector<uint8_t> bytes;
    void put(uint32_t n) { for (int i=0;i<4;++i) bytes.push_back(uint8_t(n>>(8*i))); }
    void str(std::wstring const& s) { put(uint32_t(s.size())); for (auto ch:s) put(uint32_t(ch)); }
};
struct LayoutReader {
    std::vector<uint8_t> const& bytes;
    size_t pos=0;
    bool ok=true;
    uint32_t get() {
        if (!ok || pos>bytes.size() || bytes.size()-pos<4) {ok=false;return 0;}
        uint32_t n=0; for (int i=0;i<4;++i) n|=uint32_t(bytes[pos++])<<(8*i);
        return n;
    }
    std::wstring str(size_t max) {
        auto n=get();
        if (!ok || n>max || n>(bytes.size()-pos)/4) {ok=false;return {};}
        std::wstring s;
        s.reserve(n);
        for (uint32_t i=0;i<n;++i) {
            auto ch=get();
            if (!ch || ch>0xffff) {ok=false;return {};}
            s.push_back(wchar_t(ch));
        }
        return s;
    }
};

bool EncodeLayouts(std::vector<SavedLayout> const& values, std::vector<uint8_t>& out) {
    if (values.size()>kMaxLayouts) return false;
    LayoutWriter w; w.put(0x33475445); w.put(uint32_t(values.size())); // ETG3
    std::vector<std::wstring> ids;
    for (auto const& l:values) {
        if (!ValidLayout(l) || std::find(ids.begin(),ids.end(),l.id)!=ids.end()) return false;
        ids.push_back(l.id);
        w.str(l.id); w.str(l.cohort); w.put(uint32_t(l.groups.size())); w.put(uint32_t(l.tabs.size()));
        for (auto const& g:l.groups) {
            w.put(uint32_t(g.id)); w.str(g.name); w.put(g.color); w.put(g.collapsed?1:0);
        }
        for (auto const& t:l.tabs) {w.str(t.location);w.put(uint32_t(t.group));w.str(t.title);}
        if (w.bytes.size()>kMaxStoreBytes) return false;
    }
    out=std::move(w.bytes); return true;
}

bool DecodeLayouts(std::vector<uint8_t> const& bytes, std::vector<SavedLayout>& out) {
    if (bytes.size()>kMaxStoreBytes) return false;
    LayoutReader r{bytes};
    auto magic=r.get();
    if (magic!=0x31475445 && magic!=0x32475445 && magic!=0x33475445) return false;
    auto count=r.get();
    if (!r.ok || count>kMaxLayouts) return false;
    std::vector<SavedLayout> result;
    for (uint32_t i=0;i<count;++i) {
        SavedLayout l; l.id=r.str(64); if(magic==0x33475445)l.cohort=r.str(64);
        auto groups=r.get(), tabs=r.get();
        if (!r.ok || groups>kMaxSavedGroups || tabs>kMaxSavedTabs) return false;
        for (uint32_t j=0;j<groups;++j) {
            SavedGroup g; g.id=r.get(); g.name=r.str(48); g.color=r.get();
            auto flag=r.get(); if (flag>1) return false;
            g.collapsed=flag!=0; l.groups.push_back(std::move(g));
        }
        for (uint32_t j=0;j<tabs;++j) {
            auto path=r.str(kMaxLocation);auto group=r.get();
            auto title=magic!=0x31475445?r.str(kMaxLocation):std::wstring{};
            l.tabs.push_back({std::move(path),group,std::move(title)});
        }
        if (!r.ok || !ValidLayout(l)) return false;
        for (auto const& old:result) if (old.id==l.id) return false;
        result.push_back(std::move(l));
    }
    if (!r.ok || r.pos!=bytes.size()) return false;
    out=std::move(result);return true;
}

// v1/v2 window layouts are migrated losslessly in memory. The original
// file is atomically replaced only on the next successful transaction.
std::vector<SavedLayout> IndependentGroups(std::vector<SavedLayout> const& layouts) {
    std::vector<SavedLayout> result;
    for(auto const& old:layouts) {
        for(auto const& meta:old.groups) {
            SavedLayout g=old;
            if(g.cohort.empty())g.cohort=old.id;
            if(old.groups.size()>1)g.id=old.id+L":"+std::to_wstring(meta.id);
            g.groups={meta};g.groups.front().id=1;
            for(auto& slot:g.tabs)slot.group=slot.group==meta.id?1:0;
            result.push_back(std::move(g));
        }
    }
    return result;
}
size_t SavedMemberCount(SavedLayout const& layout) {
    return std::count_if(layout.tabs.begin(),layout.tabs.end(),[](auto const& t){return t.group!=0;});
}
size_t ResolvedMemberCount(SavedLayout const& layout) {
    return std::count_if(layout.tabs.begin(),layout.tabs.end(),[](auto const& t){return t.group&&!t.location.empty();});
}

// Each saved occurrence is matched once, in native order. For automatic
// restore require the full window multiset; ambiguous duplicate reorders
// are not auto-restored. Explicit restore may keep additional unrelated
// tabs, but never guesses between extra copies of a grouped location.
struct RestorePlan {
    bool valid=false;
    std::vector<size_t> mapping; // saved index -> live index, npos if absent
    std::vector<std::wstring> missing;
    size_t unresolved=0;
};
constexpr size_t kNoSlot = size_t(-1);

RestorePlan PlanRestore(SavedLayout const& saved,std::vector<std::wstring> const& live,bool manual) {
    RestorePlan p;
    if (!ValidLayout(saved) || (!manual&&live.empty()) || live.size()>kMaxSavedTabs) return p;
    if (!manual && (live.size()!=saved.tabs.size() ||
        std::any_of(saved.tabs.begin(),saved.tabs.end(),[](auto const& t){return t.location.empty();}))) return p;
    bool exact=live.size()==saved.tabs.size();
    if (exact) for(size_t i=0;i<live.size();++i)
        if(!SameLocation(live[i],saved.tabs[i].location)) {exact=false;break;}
    if(exact) {
        p.valid=true;
        for(size_t i=0;i<live.size();++i)p.mapping.push_back(i);
        return p;
    }
    p.mapping.assign(saved.tabs.size(),kNoSlot);
    std::vector<bool> used(live.size(),false);
    for(size_t i=0;i<saved.tabs.size();++i) {
        auto const& slot=saved.tabs[i];
        if(slot.location.empty()){if(slot.group)++p.unresolved;continue;}
        size_t sc=0,lc=0;bool grouped=false;
        for(auto const& t:saved.tabs) if(SameLocation(t.location,slot.location)) {++sc;grouped|=t.group!=0;}
        for(auto const& loc:live) if(SameLocation(loc,slot.location)) ++lc;
        if(!manual && (sc!=lc || sc>1)) return {};
        if(manual && grouped && lc>sc) return {};
        size_t j=0;
        for(;j<live.size();++j) if(!used[j] && SameLocation(live[j],slot.location))break;
        if(j<live.size()) {p.mapping[i]=j;used[j]=true;}
        else if(!manual) return {};
        else if(grouped) p.missing.push_back(slot.location);
    }
    p.valid=true;return p;
}

RestorePlan PlanIndependentRestore(SavedLayout const& saved,
        std::vector<std::wstring> const& live,std::vector<uint64_t> const& membership) {
    if(live.size()!=membership.size()||saved.groups.size()!=1)return {};
    SavedLayout group=saved;group.tabs.clear();
    std::vector<size_t> slots,available;
    std::vector<std::wstring> paths;
    for(size_t i=0;i<saved.tabs.size();++i)if(saved.tabs[i].group){slots.push_back(i);group.tabs.push_back(saved.tabs[i]);}
    for(size_t i=0;i<live.size();++i)if(!membership[i]){available.push_back(i);paths.push_back(live[i]);}
    auto plan=PlanRestore(group,paths,true);
    if(!plan.valid)return {};
    std::vector<size_t> mapping(saved.tabs.size(),kNoSlot);
    for(size_t i=0;i<slots.size();++i)if(plan.mapping[i]!=kNoSlot)mapping[slots[i]]=available[plan.mapping[i]];
    plan.mapping=std::move(mapping);
    return plan;
}

struct RestoreJob;
struct GroupCloseJob {
    struct Member {winrt::weak_ref<Inspectable> item;std::wstring path;};
    enum class Phase {Prepare,WaitSave,WaitAdd,CloseNext,WaitRemove};
    Phase phase=Phase::Prepare;
    uint64_t group=0;HWND root=nullptr;
    ULONGLONG notBefore=0,deadline=0;
    bool originalCollapsed=false,expanded=false,issuedClose=false;
    size_t next=0,pendingIndex=kNoSlot;
    std::vector<Member> targets;
    std::vector<winrt::weak_ref<Inspectable>> expected;
    SavedLayout saved;
};
struct PersistBinding {winrt::weak_ref<Inspectable> item; HWND hwnd=nullptr;};
struct PersistLocation {winrt::weak_ref<Inspectable> item; std::wstring title,path;};

struct HeaderRecord {
    winrt::weak_ref<c::TabView> tab;
    winrt::weak_ref<c::DropDownButton> button;
    winrt::weak_ref<c::CommandBar> commandBar;
    winrt::weak_ref<c::AppBarButton> commandButton;
    winrt::event_token commandOpening{};
    bool commandOpeningRegistered=false;
    DWORD uiThread=0;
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
    // Remember the native selection across a close, not the last group
    // selected. Weak identities never keep a closed native item alive.
    winrt::weak_ref<Inspectable> observedSelection, selectionBeforeChange;
    bool observedSelectionKnown = false, selectionBeforeChangeKnown = false;
    bool nativeRemovalObserved = false;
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
    std::vector<OwnedTabWidth> inlineMinimums;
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
    // Persistence data is UI-thread confined except the queued flag.
    std::atomic<bool> persistTickQueued{false};
    HWND persistRoot=nullptr,persistCandidateRoot=nullptr,persistActive=nullptr,manualRoot=nullptr;
    HWND persistInteractionRoot=nullptr;
    winrt::weak_ref<Inspectable> persistActiveItem;
    unsigned persistActiveStable=0,persistPathStable=0;
    ULONGLONG persistActiveTick=0,persistPathTick=0,manualDeadline=0;
    ULONGLONG autoPathsSince=0;
    std::vector<PersistBinding> persistBindings;
    std::vector<PersistLocation> persistLocations;
    bool persistDirty=false;
    bool autoRestoreSuppressed=false;
    // Bounded UI-thread-only verification for same-title/different-path tabs.
    bool autoProbeActive=false,autoProbeAttempted=false;
    HWND autoProbeRoot=nullptr;
    ULONGLONG autoProbeDeadline=0,autoProbeSelectionTick=0;
    winrt::weak_ref<Inspectable> autoProbeOriginal,autoProbeExpected;
    std::vector<winrt::weak_ref<Inspectable>> autoProbeItems,autoProbeVisited;
    std::vector<std::pair<HWND,std::wstring>> autoProbeShell;
    unsigned persistLastResolved=UINT_MAX;
    std::vector<std::wstring> persistPaths;
    std::wstring persistWindowId,manualId,persistStatus=L"Groups will be saved automatically";
    std::vector<std::wstring> manualQueue;
    std::unordered_map<std::wstring,SavedLayout> persistLast;
    std::vector<std::wstring> releaseSavedIds;
    bool restoreNotice=false;
    std::shared_ptr<RestoreJob> restoreJob;
    std::shared_ptr<GroupCloseJob> closeJob;
};

std::mutex g_headersLock;
std::vector<std::shared_ptr<HeaderRecord>> g_headers;
std::atomic<unsigned> g_installed{0};
std::atomic<unsigned> g_removed{0};
struct ObservedCommandBar {DWORD thread; winrt::weak_ref<c::CommandBar> bar;};
std::mutex g_commandBarLock;
std::vector<ObservedCommandBar> g_commandBars;

struct ShellTabLocation {
    HWND hwnd=nullptr;
    std::wstring path;
    std::vector<std::wstring> names;
};
struct ShellWindowLocations {
    HWND root=nullptr, active=nullptr;
    DWORD process=0;
    std::vector<ShellTabLocation> tabs;
    bool complete=false;
};
struct ShellLocationSnapshot {
    ULONGLONG tick=0;
    std::vector<ShellWindowLocations> windows;
};
struct RestoreJob {
    HWND root=nullptr;
    std::vector<HWND> expected;
    std::vector<std::pair<HWND,std::wstring>> expectedPaths;
    std::vector<std::wstring> missing;
    // 0 queued/running, 1 all requested tabs verified, 2 partial/failure.
    std::atomic<int> result{0};
    std::atomic<bool> cancelled{false};
};
struct LayoutChange {
    SavedLayout layout;
    bool remove=false;
};
std::mutex g_persistLock;
std::shared_ptr<const ShellLocationSnapshot> g_locations;
std::vector<SavedLayout> g_savedLayouts;
std::vector<LayoutChange> g_layoutChanges;
std::vector<std::shared_ptr<RestoreJob>> g_restoreJobs;
struct LayoutClaim {std::weak_ptr<HeaderRecord> record;HWND root=nullptr;};
std::unordered_map<std::wstring,LayoutClaim> g_layoutClaims;
bool g_storeReady=false;

std::wstring NewLayoutId() {
    GUID id{};
    if(FAILED(CoCreateGuid(&id)))return {};
    wchar_t buf[40]{};
    if(!StringFromGUID2(id,buf,ARRAYSIZE(buf)))return {};
    return buf;
}

std::wstring LayoutStorePath() {
    DWORD size=GetEnvironmentVariableW(L"LOCALAPPDATA",nullptr,0);
    if(!size || size>32768)return {};
    std::wstring base(size,L'\0');
    DWORD got=GetEnvironmentVariableW(L"LOCALAPPDATA",base.data(),size);
    if(!got || got>=size)return {};
    base.resize(got);base+=L"\\ExplorerTabGroups";
    if(!CreateDirectoryW(base.c_str(),nullptr) && GetLastError()!=ERROR_ALREADY_EXISTS)return {};
    return base+L"\\layouts-v1.dat";
}

bool ReadLayouts(std::wstring const& path,std::vector<SavedLayout>& out,bool& legacy) {
    legacy=false;
    HANDLE file=CreateFileW(path.c_str(),GENERIC_READ,FILE_SHARE_READ|FILE_SHARE_DELETE,
        nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr);
    if(file==INVALID_HANDLE_VALUE) {
        if(GetLastError()==ERROR_FILE_NOT_FOUND){out.clear();return true;}
        return false;
    }
    LARGE_INTEGER size{};std::vector<uint8_t> bytes;
    bool ok=GetFileSizeEx(file,&size) && size.QuadPart>=8 && size.QuadPart<=kMaxStoreBytes;
    if(ok) {
        bytes.resize(static_cast<size_t>(size.QuadPart));DWORD n=0;
        ok=ReadFile(file,bytes.data(),DWORD(bytes.size()),&n,nullptr) && n==bytes.size();
    }
    CloseHandle(file);if(!ok || !DecodeLayouts(bytes,out))return false;
    auto independent=IndependentGroups(out);
    std::vector<std::wstring> ids;
    for(auto const& group:independent) {
        if(!ValidLayout(group)||std::find(ids.begin(),ids.end(),group.id)!=ids.end())return false;
        ids.push_back(group.id);
    }
    out=std::move(independent);return true;
}

bool WriteLayouts(std::wstring const& path,std::vector<SavedLayout> const& values) {
    std::vector<uint8_t> bytes;
    if(!EncodeLayouts(values,bytes))return false;
    auto id=NewLayoutId();if(id.empty())return false;
    auto temp=path+L"."+id+L".tmp";
    HANDLE file=CreateFileW(temp.c_str(),GENERIC_WRITE,0,nullptr,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr);
    if(file==INVALID_HANDLE_VALUE)return false;
    DWORD n=0;
    const bool written=WriteFile(file,bytes.data(),DWORD(bytes.size()),&n,nullptr) &&
        n==bytes.size() && FlushFileBuffers(file);
    CloseHandle(file);
    bool ok=written && MoveFileExW(temp.c_str(),path.c_str(),MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH);
    if(!ok)DeleteFileW(temp.c_str());
    return ok;
}

// Merge transactions against the latest disk state under a cross-process
// lock. An invalid or unreadable existing file is never replaced.
void ServiceLayoutStore() {
    auto path=LayoutStorePath();if(path.empty())return;
    HANDLE mutex=CreateMutexW(nullptr,FALSE,L"Local\\ExplorerTabGroups.Layouts.v1");
    if(!mutex)return;
    DWORD held=WaitForSingleObject(mutex,250);
    if(held!=WAIT_OBJECT_0 && held!=WAIT_ABANDONED){CloseHandle(mutex);return;}
    struct Unlock {HANDLE h;~Unlock(){ReleaseMutex(h);CloseHandle(h);}} unlock{mutex};
    std::vector<SavedLayout> disk;bool legacy=false;
    if(!ReadLayouts(path,disk,legacy)) {
        std::lock_guard<std::mutex> lock(g_persistLock);
        if(g_storeReady || !g_savedLayouts.empty())ETG_LOG(L"ETG persist: store unreadable; preserving file");
        g_storeReady=false;return;
    }
    std::vector<LayoutChange> changes;
    {
        std::lock_guard<std::mutex> lock(g_persistLock);
        changes.swap(g_layoutChanges);
    }
    bool changed=false;
    for(auto const& change:changes) {
        auto it=std::find_if(disk.begin(),disk.end(),[&](auto const& l){return l.id==change.layout.id;});
        if(change.remove) {
            if(it!=disk.end()){disk.erase(it);changed=true;}
        } else if(ValidLayout(change.layout)) {
            if(it!=disk.end()) {if(!SameLayout(*it,change.layout)){*it=change.layout;changed=true;}}
            else if(disk.size()<kMaxLayouts){disk.push_back(change.layout);changed=true;}
            else ETG_LOG(L"ETG persist: saved layout capacity reached; existing data retained");
        }
    }
    // Preserve a rollback copy of the exact old window-layout file before
    // the first independent-group write. Never overwrite an existing backup.
    bool backupOK=true;
    if(changed&&legacy) {
        auto backup=path+L".pre-v0.7.2.bak";
        backupOK=CopyFileW(path.c_str(),backup.c_str(),TRUE)!=FALSE;
        if(!backupOK&&GetLastError()==ERROR_FILE_EXISTS)backupOK=true;
    }
    if(changed && (!backupOK||!WriteLayouts(path,disk))) {
        std::lock_guard<std::mutex> lock(g_persistLock);
        // Older pending writes first, so a newer update wins on retry.
        g_layoutChanges.insert(g_layoutChanges.begin(),changes.begin(),changes.end());
        ETG_LOG(L"ETG persist: write or migration backup failed; will retry");return;
    }
    {
        std::lock_guard<std::mutex> lock(g_persistLock);
        g_savedLayouts=std::move(disk);g_storeReady=true;
    }
    if(changed)ETG_LOG(L"ETG persist: saved layout transaction (%u changes)",unsigned(changes.size()));
}

bool ReadShellTab(IDispatch* dispatch,ShellTabLocation& result,winrt::com_ptr<IShellBrowser>* browserOut=nullptr) {
    winrt::com_ptr<::IServiceProvider> provider;
    if(!dispatch || FAILED(dispatch->QueryInterface(__uuidof(::IServiceProvider),provider.put_void())))return false;
    winrt::com_ptr<IShellBrowser> browser;
    if(FAILED(provider->QueryService(SID_STopLevelBrowser,__uuidof(IShellBrowser),browser.put_void())))return false;
    HWND hwnd=nullptr;
    if(FAILED(browser->GetWindow(&hwnd)) || !hwnd)return false;
    // ShellBrowser's HWND is the proven per-tab identity (History uses it);
    // do not discard an enumerated browser merely because its class differs.
    result.hwnd=hwnd;
    if(browserOut){*browserOut=std::move(browser);return true;}
    // Obtain aliases and file URLs even if a background Shell view is not
    // initialized yet. The PIDL is still preferred for virtual folders.
    winrt::com_ptr<IWebBrowser2> web;
    if(SUCCEEDED(dispatch->QueryInterface(__uuidof(IWebBrowser2),web.put_void()))) {
        BSTR name=nullptr;
        if(SUCCEEDED(web->get_LocationName(&name))&&name&&*name)result.names.emplace_back(name);
        SysFreeString(name);
        BSTR url=nullptr;
        if(SUCCEEDED(web->get_LocationURL(&url))&&url&&_wcsnicmp(url,L"file:",5)==0) {
            std::vector<wchar_t> decoded(kMaxLocation+1);
            DWORD length=DWORD(decoded.size());
            if(SUCCEEDED(PathCreateFromUrlW(url,decoded.data(),&length,0))&&decoded[0])
                result.path=decoded.data();
        }
        SysFreeString(url);
    }
    winrt::com_ptr<IShellView> view;
    winrt::com_ptr<IFolderView> folder;
    winrt::com_ptr<IPersistFolder2> persist;
    if(SUCCEEDED(browser->QueryActiveShellView(view.put())) && view &&
       SUCCEEDED(view->QueryInterface(__uuidof(IFolderView),folder.put_void())) && folder &&
       SUCCEEDED(folder->GetFolder(__uuidof(IPersistFolder2),persist.put_void())) && persist) {
        PIDLIST_ABSOLUTE pidl=nullptr;
        if(SUCCEEDED(persist->GetCurFolder(&pidl))&&pidl) {
            struct FreePidl {PIDLIST_ABSOLUTE ptr;~FreePidl(){CoTaskMemFree(ptr);}} freePidl{pidl};
            wchar_t filesystem[MAX_PATH]{};
            if(SHGetPathFromIDListW(pidl,filesystem)&&filesystem[0])result.path=filesystem;
            else {
                PWSTR parsing=nullptr;
                if(SUCCEEDED(SHGetNameFromIDList(pidl,SIGDN_DESKTOPABSOLUTEPARSING,&parsing))&&parsing&&*parsing)
                    result.path=parsing;
                CoTaskMemFree(parsing);
            }
            for(auto format:{SIGDN_NORMALDISPLAY,SIGDN_PARENTRELATIVE}) {
                PWSTR name=nullptr;
                if(SUCCEEDED(SHGetNameFromIDList(pidl,format,&name))&&name&&*name)result.names.emplace_back(name);
                CoTaskMemFree(name);
            }
        }
    }
    if(result.path.size()>kMaxLocation)result.path.clear();
    // Include the filesystem leaf as an alias. Explorer may display the
    // folder name without Shell's localized/full parsing name.
    if(!result.path.empty()) {
        auto end=result.path.find_last_not_of(L"\\/");
        if(end!=std::wstring::npos) {
            auto cut=result.path.find_last_of(L"\\/",end);
            if(cut!=std::wstring::npos && cut<end)result.names.push_back(result.path.substr(cut+1,end-cut));
        }
    }
    return true; // HWND evidence is useful even if path/name is unresolved.
}

std::vector<HWND> NativeShellChildren(HWND root) {
    std::vector<HWND> result;
    for(HWND child=nullptr;(child=FindWindowExW(root,child,L"ShellTabWindowClass",nullptr))!=nullptr;) {
        result.push_back(child);if(result.size()>kMaxSavedTabs)break;
    }
    return result;
}
bool SameHandles(std::vector<HWND> a,std::vector<HWND> b) {
    if(a.size()!=b.size()) return false;
    for(auto h:a)if(std::find(b.begin(),b.end(),h)==b.end())return false;
    return true;
}
std::shared_ptr<ShellLocationSnapshot> ReadShellLocations() {
    auto snap=std::make_shared<ShellLocationSnapshot>();
    winrt::com_ptr<IShellWindows> windows;
    auto hr=CoCreateInstance(CLSID_ShellWindows,nullptr,CLSCTX_ALL,__uuidof(IShellWindows),windows.put_void());
    static HRESULT lastError=S_OK;
    if(FAILED(hr)) {
        if(lastError!=hr)ETG_LOG(L"ETG persist: ShellWindows failed 0x%08X",unsigned(hr));
        lastError=hr;return snap;
    }
    lastError=S_OK;
    long count=0;if(FAILED(windows->get_Count(&count))||count<0||count>1024)return snap;
    for(long i=0;i<count && !g_stopping.load();++i) {
        VARIANT index;VariantInit(&index);index.vt=VT_I4;index.lVal=i;
        winrt::com_ptr<IDispatch> dispatch;
        if(FAILED(windows->Item(index,dispatch.put()))||!dispatch)continue;
        ShellTabLocation tab;
        if(!ReadShellTab(dispatch.get(),tab))continue;
        HWND root=GetAncestor(tab.hwnd,GA_ROOT);
        if(!root)continue;
        wchar_t cls[64]{};
        if(!GetClassNameW(root,cls,ARRAYSIZE(cls))||std::wcscmp(cls,L"CabinetWClass")!=0)continue;
        DWORD process=0;GetWindowThreadProcessId(root,&process);
        auto it=std::find_if(snap->windows.begin(),snap->windows.end(),[&](auto const& w){return w.root==root;});
        if(it==snap->windows.end()) {
            snap->windows.push_back({root,nullptr,process,{}});it=std::prev(snap->windows.end());
        }
        if(std::none_of(it->tabs.begin(),it->tabs.end(),[&](auto const& t){return t.hwnd==tab.hwnd;}))
            it->tabs.push_back(std::move(tab));
    }
    // Keep partial observations for saving individual folder locations.
    // Only a complete matching child set is eligible for automatic restore.
    unsigned observedCount=0,resolvedCount=0,completeCount=0;
    for(auto& w:snap->windows) {
        auto native=NativeShellChildren(w.root);
        std::vector<HWND> observed;
        for(auto const& t:w.tabs){observed.push_back(t.hwnd);++observedCount;if(!t.path.empty())++resolvedCount;}
        w.active=native.empty()?nullptr:native.front();
        w.complete=!native.empty() && native.size()<=kMaxSavedTabs && SameHandles(native,observed) &&
            std::all_of(w.tabs.begin(),w.tabs.end(),[](auto const& t){return !t.path.empty();});
        if(w.complete)++completeCount;
    }
    static long previousCount=-1;static unsigned previousObserved=UINT_MAX,previousResolved=UINT_MAX,previousComplete=UINT_MAX;
    if(previousCount!=count||previousObserved!=observedCount||previousResolved!=resolvedCount||previousComplete!=completeCount) {
        previousCount=count;previousObserved=observedCount;previousResolved=resolvedCount;previousComplete=completeCount;
        ETG_LOG(L"ETG persist: shell entries=%ld tabs=%u resolved=%u windows=%u complete=%u",
            count,observedCount,resolvedCount,unsigned(snap->windows.size()),completeCount);
    }
    snap->tick=GetTickCount64();return snap;
}

bool LiveRestoreRoot(HWND root) {
    DWORD pid=0;GetWindowThreadProcessId(root,&pid);
    return !g_stopping.load() && !g_detached.load() && pid==GetCurrentProcessId() &&
        IsWindow(root) && !IsIconic(root) && GetForegroundWindow()==root;
}
bool WaitRestore(DWORD ms) {return WaitForSingleObject(g_stop,ms)==WAIT_TIMEOUT;}

bool NavigateVerifiedTab(HWND target,PCIDLIST_ABSOLUTE pidl) {
    winrt::com_ptr<IShellWindows> windows;
    if(FAILED(CoCreateInstance(CLSID_ShellWindows,nullptr,CLSCTX_ALL,__uuidof(IShellWindows),windows.put_void())))return false;
    long count=0;if(FAILED(windows->get_Count(&count))||count>1024)return false;
    for(long i=0;i<count;++i) {
        VARIANT index;VariantInit(&index);index.vt=VT_I4;index.lVal=i;
        winrt::com_ptr<IDispatch> dispatch;
        if(FAILED(windows->Item(index,dispatch.put()))||!dispatch)continue;
        ShellTabLocation tab;winrt::com_ptr<IShellBrowser> browser;
        if(ReadShellTab(dispatch.get(),tab,&browser)&&tab.hwnd==target)
            return SUCCEEDED(browser->BrowseObject(pidl,SBSP_ABSOLUTE|SBSP_SAMEBROWSER));
    }
    return false;
}

bool VerifyRestorePaths(HWND root,std::vector<std::pair<HWND,std::wstring>> const& expected) {
    auto snap=ReadShellLocations();
    for(auto const& window:snap->windows)if(window.root==root) {
        if(window.tabs.size()!=expected.size())return false;
        for(auto const& item:expected)
            if(std::none_of(window.tabs.begin(),window.tabs.end(),[&](auto const& t){
                return t.hwnd==item.first && SameLocation(t.path,item.second);
            }))return false;
        return true;
    }
    return false;
}

void RunRestoreJob(std::shared_ptr<RestoreJob> const& job) noexcept {
    int result=1;
    try {
        auto expected=job->expected;
        auto expectedPaths=job->expectedPaths;
        for(auto const& path:job->missing) {
            if(job->cancelled.load()||!LiveRestoreRoot(job->root)||!SameHandles(expected,NativeShellChildren(job->root))||
                !VerifyRestorePaths(job->root,expectedPaths)){result=2;break;}
            // Resolve and check the folder BEFORE opening a tab. Missing
            // filesystem folders never cause empty tabs to be created.
            bool filesystem=(path.size()>=3 && path[1]==L':' && (path[2]==L'\\'||path[2]==L'/')) ||
                (path.size()>2 && path[0]==L'\\' && path[1]==L'\\');
            if(filesystem) {
                auto attr=GetFileAttributesW(path.c_str());
                if(attr==INVALID_FILE_ATTRIBUTES || !(attr&FILE_ATTRIBUTE_DIRECTORY)){result=2;continue;}
            } else if(path.rfind(L"::{",0)!=0) {result=2;continue;}
            PIDLIST_ABSOLUTE pidl=nullptr;
            if(FAILED(SHParseDisplayName(path.c_str(),nullptr,&pidl,0,nullptr))||!pidl){result=2;continue;}
            struct FreePidl {PIDLIST_ABSOLUTE p;~FreePidl(){CoTaskMemFree(p);}} freePidl{pidl};
            auto native=NativeShellChildren(job->root);
            if(native.empty()||job->cancelled.load()||!LiveRestoreRoot(job->root)||!SameHandles(expected,native)){result=2;break;}
            // Explicit user restore only. The same native new-tab command
            // was previously confirmed by the independent History mod.
            DWORD_PTR ignored=0;
            if(!SendMessageTimeoutW(native.front(),WM_COMMAND,0xA21B,0,SMTO_ABORTIFHUNG|SMTO_BLOCK,1200,&ignored)){result=2;break;}
            HWND fresh=nullptr;auto deadline=GetTickCount64()+4000;
            while(!job->cancelled.load()&&LiveRestoreRoot(job->root)&&GetTickCount64()<deadline) {
                auto after=NativeShellChildren(job->root);
                if(after.size()>expected.size()) {
                    if(after.size()!=expected.size()+1)break;
                    for(auto h:after)if(std::find(expected.begin(),expected.end(),h)==expected.end())fresh=h;
                    auto want=expected;want.push_back(fresh);
                    if(!fresh||!SameHandles(want,after)){fresh=nullptr;break;}
                    break;
                }
                if(!SameHandles(expected,after)||!WaitRestore(80))break;
            }
            if(!fresh){result=2;break;}
            expected.push_back(fresh);
            bool navigated=false;deadline=GetTickCount64()+3000;
            while(!job->cancelled.load()&&LiveRestoreRoot(job->root)&&SameHandles(expected,NativeShellChildren(job->root))&&GetTickCount64()<deadline) {
                if(NavigateVerifiedTab(fresh,pidl)){navigated=true;break;}
                if(!WaitRestore(100))break;
            }
            if(!navigated){result=2;break;}
            bool verified=false;deadline=GetTickCount64()+5000;
            while(!job->cancelled.load()&&LiveRestoreRoot(job->root)&&SameHandles(expected,NativeShellChildren(job->root))&&GetTickCount64()<deadline) {
                auto snap=ReadShellLocations();
                for(auto const& w:snap->windows)if(w.root==job->root)
                    for(auto const& t:w.tabs)if(t.hwnd==fresh&&SameLocation(t.path,path))verified=true;
                if(verified||!WaitRestore(120))break;
            }
            if(!verified){result=2;break;}
            expectedPaths.push_back({fresh,path});
        }
    }catch(...){result=2;}
    job->result.store(result);
    ETG_LOG(L"ETG persist: explicit restore result=%d requested=%u",result,unsigned(job->missing.size()));
}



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
    record.persistDirty=true;
    for (auto& group : record.groups) {
        if(HasMember(group,item))group.saveDirty=true;
        group.members.erase(std::remove_if(group.members.begin(), group.members.end(),
            [&](auto const& weak) { return weak.get() == item; }), group.members.end());
    }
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
    group->saveDirty=true;record.persistDirty=true;record.autoRestoreSuppressed=true;
    for (auto& other : record.groups) if (other.id != id) {
        if(HasMember(other,item))other.saveDirty=true;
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
void AppendPersistenceMenu(std::shared_ptr<HeaderRecord> const& record,
    winrt::Windows::Foundation::Collections::IVector<c::MenuFlyoutItemBase> const& items);
void ToggleGroup(std::shared_ptr<HeaderRecord> const& record, uint64_t id);
void StartCloseGroup(std::shared_ptr<HeaderRecord> const& record,uint64_t id);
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
                record->persistDirty=true;group->saveDirty=true;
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
    if (owner && !record->persistRoot) record->persistInteractionRoot=owner;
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
    item.IsEnabled(enabled&&!record->closeJob);
    std::weak_ptr<HeaderRecord> weak = record;
    item.Click([weak, action](auto const&, auto const&) {
        if (!GroupsActive()) return;
        try {
            if (auto state = weak.lock()) {
                if(state->closeJob)return;
                if(!state->persistRoot)state->persistInteractionRoot=ExplorerOwner(GetForegroundWindow());
                action(state); ScheduleVisualRefresh(state);
            }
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
    appendAction(c::Symbol::Cancel, ActionItem(L"Close group", record,
        [id](auto const& state) {StartCloseGroup(state,id);},
        !group->members.empty()&&record->manualId.empty()));
    appendAction(c::Symbol::ClearSelection, ActionItem(L"Ungroup (keep tabs open)", record,
        [id](auto const& state) {
            auto& groups = state->groups;
            if(auto group=FindGroup(*state,id);group&&!group->savedId.empty())
                state->releaseSavedIds.push_back(group->savedId);
            state->autoRestoreSuppressed=true;
            groups.erase(std::remove_if(groups.begin(), groups.end(),
                [id](auto const& g) { return g.id == id; }), groups.end());
            state->persistDirty=true;
            // Ungroup is a live action, not a permanent saved-group deletion.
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
    AppendPersistenceMenu(record,items);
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
    record.persistDirty=true;
    if(auto g=FindGroup(record,decision.group))g->saveDirty=true;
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

// A native close can select the adjacent data item even when its visual is
// collapsed. Only redirect that selection if the previous selected native
// item really disappeared. Intentional selection/keyboard navigation stays
// native, and our own move/restore/close jobs are left alone.
bool ObserveNativeClose(HeaderRecord const& record) {
    return !record.nativeAutoBusy && !record.groupBatchBusy && !record.nativeOrderProbe &&
        !record.nativeOrderProbeReady && !record.dragGroup && !record.closeJob &&
        !record.autoProbeActive && record.manualId.empty();
}

void ClearNativeCloseEvidence(HeaderRecord& record) {
    record.selectionBeforeChange = winrt::weak_ref<Inspectable>{};
    record.selectionBeforeChangeKnown = false;
    record.nativeRemovalObserved = false;
}

void ObserveNativeSelection(HeaderRecord& record, c::TabView const& tab) {
    auto selected = tab.SelectedItem();
    auto previous = record.observedSelection.get();
    if (!ObserveNativeClose(record)) ClearNativeCloseEvidence(record);
    else if (record.observedSelectionKnown && (!selected || selected != previous)) {
        record.selectionBeforeChange = record.observedSelection;
        record.selectionBeforeChangeKnown = true;
    }
    // A null selection may occur between the close and its replacement.
    // Preserve the previous non-null identity in selectionBeforeChange.
    record.observedSelectionKnown = bool(selected);
    record.observedSelection = selected ? winrt::make_weak(selected) : winrt::weak_ref<Inspectable>{};
}

enum class CloseFallbackKind { Unavailable, Ungrouped, Expanded };

size_t PlanCloseFallback(bool confirmedClose, bool selectedHiddenOrMissing,
                         std::vector<CloseFallbackKind> const& candidates) {
    if (confirmedClose && selectedHiddenOrMissing) {
        for (auto kind : {CloseFallbackKind::Ungrouped, CloseFallbackKind::Expanded})
            for (size_t i=0;i<candidates.size();++i)
                if (candidates[i]==kind) return i;
    }
    return candidates.size();
}

// Keep the native selected tab visible; never create/close a tab to collapse.
void ToggleGroup(std::shared_ptr<HeaderRecord> const& record, uint64_t id) {
    if (!GroupsActive()||record->closeJob) return;
    auto tab = record->tab.get();
    if (!tab) return;
    PruneGroups(*record, tab);
    auto group = FindGroup(*record, id);
    if (!group) return;
    if (group->collapsed) {
        group->collapsed = false;
        record->persistDirty=true;group->saveDirty=true;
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
    record->persistDirty=true;group->saveDirty=true;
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

// MinWidth is a temporary floor for visible tabs when native Equal mode
// still counts collapsed members. Leave Explorer's Width itself untouched.
bool OwnsInlineMinimum(OwnedTabWidth const& entry, c::TabViewItem const& tab) {
    auto property = x::FrameworkElement::MinWidthProperty();
    return tab && entry.tab.get() == tab && !tab.GetBindingExpression(property) &&
        winrt::unbox_value_or<double>(tab.ReadLocalValue(property),NAN) == entry.applied &&
        tab.MinWidth() == entry.applied;
}

void RestoreInlineWidths(HeaderRecord& record) noexcept {
    for (auto const& entry : record.inlineMinimums) try {
        if (auto tab = entry.tab.get())
            if (OwnsInlineMinimum(entry,tab))
                tab.ClearValue(x::FrameworkElement::MinWidthProperty());
    } catch (...) {}
    record.inlineMinimums.clear();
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

// Explorer's normal full-width tab on the tested template is 240 DIPs.
// Only compensate for tabs hidden by our groups; never make tabs wider than
// their normal preferred width or the already guarded visible-tab budget.
constexpr double kNormalExplorerTabWidth = 240.0;

double PlanInlineMinimum(double cap, double preferred, double nativeWidth,
                         double nativeMin, double nativeMax, bool hasHidden) {
    if (!hasHidden || cap <= 0 || !std::isfinite(cap) ||
        !std::isfinite(preferred) || !std::isfinite(nativeWidth) ||
        !std::isfinite(nativeMin) || std::isnan(nativeMax)) return 0;
    const double target = (std::min)({cap,preferred,nativeMax});
    return target > nativeWidth+0.5 && target > nativeMin+0.5 ? target : 0;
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
        bool hasHidden = false;
        double margins = 0;
        for (auto const& v : visuals) {
            if (!v.container) {
                // Count potentially visible, unrealized items as well.
                if (!GroupHidden(record,v.groupId)) ++visibleCount;
                else hasHidden = true;
                continue;
            }
            if (v.container.Visibility() != x::Visibility::Visible) {
                if (GroupHidden(record,v.groupId) && OwnsHidden(record,v)) hasHidden = true;
                continue;
            }
            ++visibleCount;
            visible.push_back(v.container);
            auto margin = v.container.Margin();
            margins += margin.Left+margin.Right;
        }
        auto cap = PlanInlineWidthCap(budget,margins,visibleCount);
        // Prefer the template's resource when exposed; otherwise retain the
        // full tab width observed on Explorer. No native Width or binding is
        // replaced, and all floors are cleared on expansion or teardown.
        double preferred = kNormalExplorerTabWidth;
        if (hasHidden) try {
            auto key = winrt::box_value(winrt::hstring(L"TabViewItemMaxWidth"));
            auto resources = tab.Resources();
            if (resources && resources.HasKey(key)) {
                auto value = winrt::unbox_value_or<double>(resources.Lookup(key),NAN);
                if (std::isfinite(value) && value >= 96) preferred = value;
            }
        } catch (...) {} // Resource may be private to the native template.
        auto minimumProperty = x::FrameworkElement::MinWidthProperty();
        auto& minimums = record.inlineMinimums;
        bool changed = false;
        // Release obsolete floors before changing maximums. A smaller
        // viewport must never retain the previously applied larger floor.
        for (auto it = minimums.begin(); it != minimums.end();) {
            auto item = it->tab.get();
            const bool owned = OwnsInlineMinimum(*it,item);
            if (!owned || std::find(visible.begin(),visible.end(),item) == visible.end() ||
                PlanInlineMinimum(cap,preferred,item.Width(),it->original,item.MaxWidth(),hasHidden) != it->applied) {
                if (owned) item.ClearValue(minimumProperty);
                it = minimums.erase(it);
                changed = true;
            } else ++it;
        }
        // Keep the existing maximum-width/overflow behavior.
        auto property = x::FrameworkElement::MaxWidthProperty();
        auto needed = [&](c::TabViewItem const& item, double original) {
            return cap > 0 && std::isfinite(item.Width()) &&
                item.Width() > cap+0.5 && original > cap+0.5 &&
                item.MinWidth() <= cap;
        };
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
        // Native Equal mode can leave Width small even though most native
        // items have been collapsed. Raise only the visible containers to
        // the available normal width, without changing the native Width.
        if (hasHidden) for (auto const& item : visible) {
            if (item.ReadLocalValue(minimumProperty) != x::DependencyProperty::UnsetValue() ||
                item.GetBindingExpression(minimumProperty)) continue;
            auto original = item.MinWidth();
            auto target = PlanInlineMinimum(cap,preferred,item.Width(),original,item.MaxWidth(),true);
            if (target <= 0) continue;
            minimums.push_back({winrt::make_weak(item),original,target});
            item.MinWidth(target);
            changed = true;
        }
        if (changed)
            ETG_LOG(L"ETG overflow: tab-budget=%.1f margins=%.1f visible=%u cap=%.1f capped=%u widened=%u",
                budget,margins,unsigned(visibleCount),cap,unsigned(widths.size()),unsigned(minimums.size()));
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
            record->persistDirty=true;
            if(auto moved=FindGroup(*record,group))moved->saveDirty=true;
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
            if (state->inlineWidths.empty() && state->inlineMinimums.empty() && NeedsNativeWidthRefresh(before,settled)) {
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

// UI-thread evidence; never dereference XAML objects on the Shell worker.
struct TabLocationEvidence {
    std::vector<std::wstring> names;
    std::wstring hint;
    HWND known=nullptr;
};
using CandidateGraph=std::vector<std::vector<size_t>>;

bool NameMatches(TabLocationEvidence const& e,ShellTabLocation const& t) {
    if(SameLocation(e.hint,t.path))return true;
    for(auto const& name:e.names) {
        if(SameLocation(name,t.path))return true;
        for(auto const& alias:t.names)if(SameLocation(name,alias))return true;
    }
    return false;
}

CandidateGraph BuildGraph(std::vector<TabLocationEvidence> const& evidence,
                           ShellWindowLocations const& shell,size_t selected,bool useKnown) {
    CandidateGraph edges(evidence.size());
    if(evidence.size()!=shell.tabs.size())return {};
    for(size_t i=0;i<evidence.size();++i) {
        auto const& e=evidence[i];
        bool exactHint=false;
        for(auto const& t:shell.tabs)if(SameLocation(e.hint,t.path))exactHint=true;
        for(size_t j=0;j<shell.tabs.size();++j) {
            auto const& t=shell.tabs[j];
            if(i==selected && t.hwnd!=shell.active)continue;
            if(exactHint && !SameLocation(e.hint,t.path))continue;
            if(useKnown && i!=selected && e.known && e.known!=t.hwnd)continue;
            if(NameMatches(e,t))edges[i].push_back(j);
        }
    }
    return edges;
}

bool PerfectMatch(CandidateGraph const& edges,std::vector<size_t>& mapping) {
    const auto n=edges.size();if(!n)return false;
    std::vector<size_t> owner(n,kNoSlot);
    mapping.assign(n,kNoSlot);
    for(size_t row=0;row<n;++row) {
        std::vector<bool> seen(n,false);
        auto place=[&](auto&& self,size_t i)->bool {
            for(auto j:edges[i]) {
                if(j>=n || seen[j])continue;
                seen[j]=true;
                if(owner[j]==kNoSlot || self(self,owner[j])) {owner[j]=i;mapping[i]=j;return true;}
            }
            return false;
        };
        if(!place(place,row))return false;
    }
    return true;
}

// Reject any feasible perfect match assigning a DIFFERENT location to
// a tab. Multiple HWNDs at the same path are equivalent for disk identity.
bool UnambiguousPaths(CandidateGraph const& edges,ShellWindowLocations const& shell,
                        std::vector<size_t>& mapping,std::vector<std::wstring>& paths,
                        size_t* ambiguousRow=nullptr) {
    if(ambiguousRow)*ambiguousRow=kNoSlot;
    if(!PerfectMatch(edges,mapping))return false;
    paths.clear();
    for(size_t i=0;i<edges.size();++i) {
        auto const& path=shell.tabs[mapping[i]].path;
        if(path.empty())return false;
        for(auto alt:edges[i])if(!SameLocation(path,shell.tabs[alt].path)) {
            auto alternate=edges;alternate[i]={alt};
            std::vector<size_t> ignored;
            if(PerfectMatch(alternate,ignored)) {
                if(ambiguousRow)*ambiguousRow=i;
                return false;
            }
        }
        paths.push_back(path);
    }
    return true;
}

TabLocationEvidence ReadTabEvidence(HeaderRecord& record,c::TabView const& tab,NativeVisual const& visual) {
    TabLocationEvidence e;
    auto add=[&](winrt::hstring const& str){if(!str.empty())e.names.emplace_back(str.c_str());};
    if(visual.container) {
        try {add(x::Automation::AutomationProperties::GetName(visual.container));}catch(...){}
        try {add(winrt::unbox_value_or<winrt::hstring>(visual.container.Header(),winrt::hstring{}));}catch(...){}
        try {
            auto tip=c::ToolTipService::GetToolTip(visual.container);
            if(auto tool=tip.try_as<c::ToolTip>())tip=tool.Content();
            auto text=winrt::unbox_value_or<winrt::hstring>(tip,winrt::hstring{});
            if(!text.empty())e.hint=text.c_str();
        }catch(...){}
        if(e.hint.empty())try {
            auto help=x::Automation::AutomationProperties::GetHelpText(visual.container);
            if(!help.empty())e.hint=help.c_str();
        }catch(...){}
    }
    if(e.names.empty()) {
        auto title=MemberName(record,tab,visual.item);
        if(title!=L"Explorer tab")e.names.push_back(std::move(title));
    }
    for(auto const& binding:record.persistBindings)
        if(binding.item.get()==visual.item){e.known=binding.hwnd;break;}
    return e;
}

bool ResolveWindowLocations(HeaderRecord& record,c::TabView const& tab,
    std::vector<NativeVisual> const& visuals,ShellLocationSnapshot const& snap,
    std::vector<std::wstring>& paths,ShellWindowLocations const*& window,size_t* ambiguousRow=nullptr) {
    if(ambiguousRow)*ambiguousRow=kNoSlot;
    if(visuals.empty()||visuals.size()>kMaxSavedTabs)return false;
    size_t selected=kNoSlot;
    std::vector<TabLocationEvidence> evidence;
    auto selectedItem=tab.SelectedItem();
    for(size_t i=0;i<visuals.size();++i) {
        if(visuals[i].item==selectedItem)selected=i;
        evidence.push_back(ReadTabEvidence(record,tab,visuals[i]));
    }
    if(selected==kNoSlot)return false;
    std::vector<ShellWindowLocations const*> candidates;
    for(auto const& shell:snap.windows) {
        if(!shell.complete||shell.process!=GetCurrentProcessId()||shell.tabs.size()!=visuals.size())continue;
        if(record.persistRoot && shell.root!=record.persistRoot)continue;
        if(record.manualRoot && shell.root!=record.manualRoot)continue;
        if(!record.persistRoot && record.persistInteractionRoot && shell.root!=record.persistInteractionRoot)continue;
        auto edges=BuildGraph(evidence,shell,selected,false);
        std::vector<size_t> map;
        if(PerfectMatch(edges,map))candidates.push_back(&shell);
    }
    if(candidates.size()!=1)return false;
    window=candidates.front();
    // Observe the exact same selected model item and active native HWND
    // in two independent Shell snapshots before trusting an active binding.
    if(record.persistActiveItem.get()!=selectedItem || record.persistActive!=window->active ||
       record.persistCandidateRoot!=window->root) {
        record.persistActiveItem=winrt::make_weak(selectedItem);
        record.persistActive=window->active;record.persistCandidateRoot=window->root;
        record.persistActiveStable=0;record.persistActiveTick=0;
    }
    if(record.persistActiveTick!=snap.tick){record.persistActiveTick=snap.tick;++record.persistActiveStable;}
    if(record.persistActiveStable<2)return false;
    record.persistRoot=window->root;
    auto& bindings=record.persistBindings;
    bindings.erase(std::remove_if(bindings.begin(),bindings.end(),[&](auto const& b){
        auto item=b.item.get();
        return !item || item==selectedItem || b.hwnd==window->active ||
            std::none_of(visuals.begin(),visuals.end(),[&](auto const& v){return v.item==item;}) ||
            std::none_of(window->tabs.begin(),window->tabs.end(),[&](auto const& t){return t.hwnd==b.hwnd;});
    }),bindings.end());
    bindings.push_back({winrt::make_weak(selectedItem),window->active});
    bindings.erase(std::remove_if(bindings.begin(),bindings.end(),[&](auto const& b){
        auto i=std::find_if(visuals.begin(),visuals.end(),[&](auto const& v){return v.item==b.item.get();});
        auto t=std::find_if(window->tabs.begin(),window->tabs.end(),[&](auto const& x){return x.hwnd==b.hwnd;});
        return i!=visuals.end() && t!=window->tabs.end() && !NameMatches(evidence[size_t(i-visuals.begin())],*t);
    }),bindings.end());
    // Rebuild known handles after assigning the selected item. A stale
    // binding after a native change may narrow to no candidate; fail open
    // and retry on a later stable observation instead of guessing.
    for(size_t i=0;i<visuals.size();++i) {
        evidence[i].known=nullptr;
        for(auto const& b:bindings)if(b.item.get()==visuals[i].item) {evidence[i].known=b.hwnd;break;}
    }
    auto graph=BuildGraph(evidence,*window,selected,true);
    std::vector<size_t> mapping;
    if(!UnambiguousPaths(graph,*window,mapping,paths,ambiguousRow))return false;
    // A singleton candidate proves a native HWND mapping; duplicate paths
    // with indistinguishable HWNDs are deliberately NOT cached as HWNDs.
    for(size_t i=0;i<graph.size();++i)if(graph[i].size()==1 && i!=selected) {
        HWND handle=window->tabs[mapping[i]].hwnd;
        if(std::none_of(bindings.begin(),bindings.end(),[&](auto const& b){return b.item.get()==visuals[i].item||b.hwnd==handle;}))
            bindings.push_back({winrt::make_weak(visuals[i].item),handle});
    }
    return true;
}

bool ClaimLayout(std::shared_ptr<HeaderRecord> const& state,std::wstring const& id,HWND root) {
    std::lock_guard<std::mutex> lock(g_persistLock);
    auto it=g_layoutClaims.find(id);
    if(it!=g_layoutClaims.end()) {
        auto owner=it->second.record.lock();
        if(owner && owner!=state && IsWindow(it->second.root))return false;
    }
    g_layoutClaims[id]={state,root};return true;
}
void ReleaseClaim(std::shared_ptr<HeaderRecord> const& state,std::wstring const& id) {
    std::lock_guard<std::mutex> lock(g_persistLock);
    auto it=g_layoutClaims.find(id);
    if(it!=g_layoutClaims.end() && it->second.record.lock()==state)g_layoutClaims.erase(it);
}

bool GroupIsLive(HeaderRecord const& record,std::wstring const& id) {
    return std::any_of(record.groups.begin(),record.groups.end(),[&](auto const& g){return g.savedId==id;});
}
bool GroupClaimed(std::wstring const& id,std::shared_ptr<HeaderRecord> const& self) {
    std::lock_guard<std::mutex> lock(g_persistLock);
    auto it=g_layoutClaims.find(id);
    if(it==g_layoutClaims.end())return false;
    auto owner=it->second.record.lock();
    return owner && owner!=self && IsWindow(it->second.root);
}

SavedLayout CaptureGroupLayout(HeaderRecord& record,c::TabView const& tab,Group const& group,
                               std::vector<NativeVisual> const& visuals,
                               std::vector<std::wstring> const& paths) {
    SavedLayout saved; saved.id=group.savedId;saved.cohort=record.persistWindowId;
    saved.groups.push_back({1,group.name,group.color,group.collapsed});
    for(size_t i=0;i<visuals.size();++i) {
        auto title=MemberName(record,tab,visuals[i].item);
        auto path=i<paths.size()?paths[i]:std::wstring{};
        saved.tabs.push_back({std::move(path),visuals[i].groupId==group.id?1ull:0ull,std::move(title)});
    }
    return saved;
}

void QueueLayoutChange(LayoutChange change) {
    std::lock_guard<std::mutex> lock(g_persistLock);
    auto& queue=g_layoutChanges;
    queue.erase(std::remove_if(queue.begin(),queue.end(),[&](auto const& c){return c.layout.id==change.layout.id;}),queue.end());
    queue.push_back(std::move(change));
    if(g_persistWake)SetEvent(g_persistWake);
}

struct GroupRestoreEntry {SavedLayout saved; RestorePlan plan; bool partial=false;};

// All comparisons are full locations, not display names. The shell child
// enumeration order is deliberately NOT treated as the native visual order.
bool SamePathMultiset(std::vector<std::wstring> const& first,std::vector<std::wstring> const& second) {
    if(first.empty()||first.size()!=second.size())return false;
    std::vector<bool> used(second.size(),false);
    for(auto const& path:first) {
        size_t j=0;
        for(;j<second.size();++j)if(!used[j]&&SameLocation(path,second[j]))break;
        if(j==second.size())return false;
        used[j]=true;
    }
    return true;
}

// Recover only missing NON-member context from compatible independent
// records of the same saved window. Never invent a member's location or
// combine contexts whose saved positions, names or resolved paths conflict.
// This augments temporary restore copies only; the disk format is unchanged.
std::vector<SavedLayout> CompleteAutoContexts(std::vector<SavedLayout> const& layouts) {
    auto result=layouts;
    for(auto& l:result) {
        if(l.cohort.empty()||l.groups.size()!=1||!SavedMemberCount(l)||
            ResolvedMemberCount(l)!=SavedMemberCount(l))continue;
        if(std::none_of(l.tabs.begin(),l.tabs.end(),[](auto const& t){return t.location.empty();}))continue;
        auto combined=l;
        bool conflict=false;
        for(auto const& peer:layouts) {
            if(peer.id==l.id||peer.cohort!=l.cohort||peer.tabs.size()!=l.tabs.size()||
                peer.groups.size()!=1||!SavedMemberCount(peer)||
                ResolvedMemberCount(peer)!=SavedMemberCount(peer))continue;
            bool compatible=true;
            for(size_t i=0;i<l.tabs.size();++i) {
                auto const& a=l.tabs[i];auto const& b=peer.tabs[i];
                if((a.group&&b.group)||!SameLocation(a.title,b.title)||
                    (!a.location.empty()&&!b.location.empty()&&!SameLocation(a.location,b.location))) {
                    compatible=false;break;
                }
            }
            if(!compatible)continue;
            for(size_t i=0;i<l.tabs.size();++i) {
                auto& a=combined.tabs[i];auto const& b=peer.tabs[i];
                if(b.location.empty())continue;
                if(a.location.empty()&&!a.group)a.location=b.location;
                else if(!a.location.empty()&&!SameLocation(a.location,b.location)){conflict=true;break;}
            }
            if(conflict)break;
        }
        if(!conflict)l=std::move(combined);
    }
    return result;
}


// An automatic match may attach ONLY a complete group's exact saved
// member locations. Nonmembers are context, not prerequisites. An
// extra occurrence of a member path is ambiguous without an exact
// full-window match, so do not guess which occurrence belongs to it.
RestorePlan PlanAutoMembers(SavedLayout const& saved,std::vector<std::wstring> const& live) {
    RestorePlan plan;
    if(!ValidLayout(saved)||saved.groups.size()!=1||!SavedMemberCount(saved)||
        SavedMemberCount(saved)!=ResolvedMemberCount(saved)||live.empty()||live.size()>kMaxSavedTabs)return plan;
    plan.mapping.assign(saved.tabs.size(),kNoSlot);
    std::vector<bool> used(live.size(),false);
    for(size_t i=0;i<saved.tabs.size();++i) {
        auto const& slot=saved.tabs[i];
        if(!slot.group)continue;
        size_t expected=0,actual=0;
        for(auto const& other:saved.tabs)if(other.group&&SameLocation(slot.location,other.location))++expected;
        for(auto const& path:live)if(SameLocation(slot.location,path))++actual;
        // Multiple copies of the exact same path require the strict
        // full-window plan. Different paths with identical names are OK.
        if(expected!=1||actual!=1)return {};
        for(size_t j=0;j<live.size();++j)if(!used[j]&&SameLocation(slot.location,live[j])) {
            plan.mapping[i]=j;used[j]=true;break;
        }
        if(plan.mapping[i]==kNoSlot)return {};
    }
    plan.valid=true;return plan;
}

// For the fallback, keep each group's members in saved order and place
// the group at its leftmost restored member. Never reorder ordinary tabs
// relative to each other or rely on Shell enumeration order.
std::vector<size_t> PlanMemberOrder(size_t count,std::vector<std::vector<size_t>> const& groups) {
    std::vector<size_t> owner(count,kNoSlot),anchors(groups.size(),count),order;
    for(size_t g=0;g<groups.size();++g) {
        if(groups[g].empty())return {};
        for(auto i:groups[g]) {
            if(i>=count||owner[i]!=kNoSlot)return {};
            owner[i]=g;anchors[g]=(std::min)(anchors[g],i);
        }
    }
    for(size_t i=0;i<count;++i) {
        auto g=owner[i];
        if(g==kNoSlot)order.push_back(i);
        else if(anchors[g]==i)order.insert(order.end(),groups[g].begin(),groups[g].end());
    }
    return order;
}

bool ContainsGroupPaths(SavedLayout const& saved,std::vector<std::wstring> const& live) {
    if(!SavedMemberCount(saved)||SavedMemberCount(saved)!=ResolvedMemberCount(saved))return false;
    std::vector<bool> used(live.size(),false);
    for(auto const& slot:saved.tabs)if(slot.group) {
        size_t j=0;
        for(;j<live.size();++j)if(!used[j]&&SameLocation(slot.location,live[j]))break;
        if(j==live.size())return false;
        used[j]=true;
    }
    return true;
}

bool HasUniqueAutoProbeContext(std::shared_ptr<HeaderRecord> const& record,
        ShellLocationSnapshot const& snap,ShellWindowLocations const& window,
        std::vector<SavedLayout> const& saved) {
    if(!window.complete)return false;
    std::vector<std::wstring> live;
    for(auto const& t:window.tabs)live.push_back(t.path);
    bool found=false;
    std::vector<bool> assigned(live.size(),false);
    for(auto const& l:saved) {
        auto plan=PlanAutoMembers(l,live);
        if(!plan.valid)continue;
        if(GroupClaimed(l.id,record))return false;
        for(size_t i=0;i<l.tabs.size();++i)if(l.tabs[i].group) {
            auto index=plan.mapping[i];
            if(index>=live.size()||assigned[index])return false;
            assigned[index]=true;
        }
        for(auto const& w:snap.windows)if(w.root!=window.root) {
            std::vector<std::wstring> other;
            for(auto const& t:w.tabs)other.push_back(t.path);
            if(ContainsGroupPaths(l,other))return false;
        }
        found=true;
    }
    return found;
}

// Selection-only verification; never navigate, add, remove or reorder a
// native item during this probe. If the user changes selection or the
// window changes, stop rather than override the user's new selection.
void FinishAutoProbe(HeaderRecord& record,c::TabView const& tab,bool restoreOriginal) noexcept {
    if(!record.autoProbeActive)return;
    try {
        auto original=record.autoProbeOriginal.get();
        auto expected=record.autoProbeExpected.get();
        record.autoProbeActive=false;
        if(restoreOriginal&&original&&expected&&tab.SelectedItem()==expected&&ItemPresent(tab,original))
            tab.SelectedItem(original);
    }catch(...) {record.autoProbeActive=false;}
    ETG_LOG(L"ETG persist: same-title verification ended (selected=%u return-to-original=%d)",
        unsigned(record.autoProbeVisited.size()),int(restoreOriginal));
    record.autoProbeOriginal=winrt::weak_ref<Inspectable>{};
    record.autoProbeExpected=winrt::weak_ref<Inspectable>{};
    record.autoProbeItems.clear();record.autoProbeVisited.clear();record.autoProbeShell.clear();
    record.autoProbeRoot=nullptr;
    record.autoProbeSelectionTick=0;record.autoProbeDeadline=0;
    ClearNativeCloseEvidence(record);
}

bool AutoProbeStillValid(HeaderRecord& record,c::TabView const& tab,
        std::vector<NativeVisual> const& visuals,ShellLocationSnapshot const& snap) {
    if(!record.autoProbeActive)return true;
    auto expected=record.autoProbeExpected.get();
    if(!expected||tab.SelectedItem()!=expected) {
        FinishAutoProbe(record,tab,false);return false;
    }
    bool same=visuals.size()==record.autoProbeItems.size();
    if(same)for(size_t i=0;i<visuals.size();++i)
        if(visuals[i].item!=record.autoProbeItems[i].get()){same=false;break;}
    if(!same||GetTickCount64()>record.autoProbeDeadline||
        !LiveRestoreRoot(record.autoProbeRoot)) {
        FinishAutoProbe(record,tab,true);return false;
    }
    auto shell=std::find_if(snap.windows.begin(),snap.windows.end(),[&](auto const& w){return w.root==record.autoProbeRoot;});
    if(shell==snap.windows.end()||!shell->complete)return false; // await a settled Shell poll
    same=shell->tabs.size()==record.autoProbeShell.size();
    if(same)for(auto const& t:record.autoProbeShell)
        if(std::none_of(shell->tabs.begin(),shell->tabs.end(),[&](auto const& l){
            return l.hwnd==t.first&&SameLocation(l.path,t.second);
        })){same=false;break;}
    if(!same){FinishAutoProbe(record,tab,true);return false;}
    // Never confirm a probe against a Shell snapshot captured before it selected.
    return snap.tick>record.autoProbeSelectionTick;
}

bool StepAutoProbe(std::shared_ptr<HeaderRecord> const& record,c::TabView const& tab,
        std::vector<NativeVisual> const& visuals,ShellLocationSnapshot const& snap,
        ShellWindowLocations const& window,size_t row,std::vector<SavedLayout> const& saved) {
    if(row>=visuals.size()||!visuals[row].item||!visuals[row].container||
        visuals[row].container.Visibility()!=x::Visibility::Visible||
        !LiveRestoreRoot(window.root)||!HasUniqueAutoProbeContext(record,snap,window,saved))return false;
    if(!record->autoProbeActive) {
        if(record->autoProbeAttempted)return false;
        LASTINPUTINFO input{sizeof(LASTINPUTINFO)};
        // Let the initiating Explorer launch/interaction settle.
        if(GetLastInputInfo(&input)&&DWORD(GetTickCount()-input.dwTime)<750)return false;
        record->autoProbeAttempted=true;record->autoProbeActive=true;
        record->autoProbeRoot=window.root;record->autoProbeDeadline=GetTickCount64()+20000;
        auto original=tab.SelectedItem();
        record->autoProbeOriginal=original?winrt::make_weak(original):winrt::weak_ref<Inspectable>{};
        record->autoProbeExpected=record->autoProbeOriginal;
        for(auto const& v:visuals)record->autoProbeItems.push_back(winrt::make_weak(v.item));
        for(auto const& t:window.tabs)record->autoProbeShell.push_back({t.hwnd,t.path});
    }
    auto item=visuals[row].item;
    if(record->autoProbeRoot!=window.root||record->autoProbeVisited.size()>=8||
        item==tab.SelectedItem()||std::any_of(record->autoProbeVisited.begin(),record->autoProbeVisited.end(),
            [&](auto const& visited){return visited.get()==item;}))return false;
    record->autoProbeVisited.push_back(winrt::make_weak(item));
    record->autoProbeExpected=winrt::make_weak(item);
    record->autoProbeSelectionTick=snap.tick;
    record->persistActiveStable=0;record->persistActiveTick=0;
    record->persistPathStable=0;record->persistPathTick=0;
    tab.SelectedItem(item);
    if(tab.SelectedItem()!=item){FinishAutoProbe(*record,tab,false);return false;}
    ETG_LOG(L"ETG persist: verifying same-title tab identity %u",unsigned(record->autoProbeVisited.size()));
    return true;
}

// 0 = ungrouped, 1 = expanded, 2 = collapsed. Preserve the initial active
// tab if visible; otherwise leave a visible ungrouped/expanded tab selected.
// Only when no visible alternative exists may the selected group expand.
size_t PlanRestoredSelection(std::vector<unsigned> const& state,size_t preferred) {
    if(preferred<state.size()&&state[preferred]<2)return preferred;
    for(auto priority:{0u,1u})
        for(size_t i=0;i<state.size();++i)if(state[i]==priority)return i;
    return preferred<state.size()?preferred:state.size();
}

// Prepare all membership and claims before modifying the native model. For
// a manual restore the plan contains only ungrouped matches. Automatic
// restore also accepts independently verified, non-overlapping members.
bool ApplyRestoredGroups(std::shared_ptr<HeaderRecord> const& record,c::TabView const& tab,
                         std::vector<NativeVisual> const& visuals,
                         std::vector<GroupRestoreEntry> const& entries,bool automatic) {
    if(entries.empty()||(automatic&&!record->groups.empty()))return false;
    std::vector<Group> added;
    std::vector<bool> assigned(visuals.size(),false);
    std::vector<size_t> ordered;
    std::vector<std::vector<size_t>> memberOrders;
    uint64_t next=record->nextGroupId;
    for(auto const& e:entries) {
        if(e.saved.groups.size()!=1||!e.plan.valid||e.plan.mapping.size()!=e.saved.tabs.size()||
           GroupIsLive(*record,e.saved.id))return false;
        auto const& meta=e.saved.groups.front();
        Group group{next++,meta.name,meta.color,{},meta.collapsed};
        group.savedId=e.saved.id;group.saveDirty=false;group.savePartial=e.partial;
        std::vector<size_t> memberOrder;
        for(size_t i=0;i<e.saved.tabs.size();++i) {
            if(!e.saved.tabs[i].group)continue;
            auto index=e.plan.mapping[i];
            if(index==kNoSlot)continue;
            if(index>=visuals.size()||visuals[index].groupId||assigned[index]||!visuals[index].item)return false;
            assigned[index]=true;
            group.members.push_back(winrt::make_weak(visuals[index].item));
            ordered.push_back(index);memberOrder.push_back(index);
        }
        if(group.members.empty())return false;
        memberOrders.push_back(std::move(memberOrder));
        added.push_back(std::move(group));
    }
    if(automatic) {
        // Preserve exact historical order only when all records agree
        // on a complete bijection. Otherwise group the verified members.
        auto exact=entries.front().plan.mapping;
        bool full=exact.size()==visuals.size();
        std::vector<bool> used(visuals.size(),false);
        if(full)for(auto i:exact){if(i>=visuals.size()||used[i]){full=false;break;}used[i]=true;}
        if(full)for(auto const& e:entries)if(e.plan.mapping!=exact){full=false;break;}
        ordered=full?std::move(exact):PlanMemberOrder(visuals.size(),memberOrders);
        if(ordered.size()!=visuals.size())return false;
    }
    // Claim each independent group before creating any live membership.
    std::vector<std::wstring> claimed;
    for(auto const& e:entries) {
        if(!ClaimLayout(record,e.saved.id,record->persistRoot)) {
            for(auto const& id:claimed)ReleaseClaim(record,id);
            return false;
        }
        claimed.push_back(e.saved.id);
    }
    const auto newGroupId=added.front().id;
    if(automatic) {
        record->persistWindowId=entries.front().saved.cohort;
        // History can leave the last restored member selected. Select a
        // visible alternative before restoring the saved collapse flags.
        try {
            auto preferred=record->autoProbeActive?record->autoProbeOriginal.get():tab.SelectedItem();
            if(!preferred)preferred=tab.SelectedItem();
            size_t slot=kNoSlot;
            std::vector<unsigned> states;
            for(size_t i=0;i<visuals.size();++i) {
                auto const& v=visuals[i];
                if(v.item==preferred)slot=i;
                unsigned kind=0;
                for(auto const& g:added)if(HasMember(g,v.item)){kind=g.collapsed?2u:1u;break;}
                // Unavailable containers cannot be chosen as visible alternatives.
                if(!v.container||v.container.Visibility()!=x::Visibility::Visible)kind=2;
                states.push_back(kind);
            }
            auto target=PlanRestoredSelection(states,slot);
            if(target<visuals.size()&&tab.SelectedItem()!=visuals[target].item)
                tab.SelectedItem(visuals[target].item);
        }catch(...) {ETG_LOG(L"ETG persist: restored selection unavailable; keep native selection");}
        FinishAutoProbe(*record,tab,false);
    }
    record->nextGroupId=next;record->autoRestoreSuppressed=true;
    for(auto& group:added)record->groups.push_back(std::move(group));
    for(auto const& e:entries) {
        record->persistLast[e.saved.id]=e.saved;
        for(size_t i=0;i<e.saved.tabs.size();++i) {
            auto index=e.plan.mapping[i];
            if(index==kNoSlot||index>=visuals.size()||e.saved.tabs[i].location.empty())continue;
            auto item=visuals[index].item;auto const& path=e.saved.tabs[i].location;
            auto title=MemberName(*record,tab,item);
            auto& cache=record->persistLocations;
            auto existing=std::find_if(cache.begin(),cache.end(),[&](auto const& x){return x.item.get()==item;});
            if(existing==cache.end())cache.push_back({winrt::make_weak(item),std::move(title),path});
            else {existing->title=std::move(title);existing->path=path;}
        }
    }
    // Existing native tabs are moved only by the previously verified
    // one-item vector operation. Non-target tabs retain relative order.
    std::vector<Inspectable> current,desired;
    std::vector<bool> used(visuals.size(),false);
    for(auto const& v:visuals)current.push_back(v.item);
    size_t first=visuals.size();
    for(auto i:ordered){used[i]=true;first=(std::min)(first,i);}
    for(size_t i=0;i<first;++i)if(!used[i])desired.push_back(current[i]);
    for(auto i:ordered)desired.push_back(current[i]);
    for(size_t i=first;i<current.size();++i)if(!used[i])desired.push_back(current[i]);
    if(desired.size()!=current.size())desired=current;
    auto selected=tab.SelectedItem();
    auto baseline=MeasureNativeLayout(tab,visuals);
    bool touched=false,ok=true;unsigned moves=0;
    try {
        GroupBatchGuard guard(*record);
        for(size_t to=0;to<desired.size();++to) {
            if(current[to]==desired[to])continue;
            auto found=std::find(current.begin()+to,current.end(),desired[to]);
            if(found==current.end()||moves>=64||record->nativeAutoDisabled){ok=false;break;}
            size_t from=size_t(found-current.begin());
            auto actual=SnapshotTabs(*record,tab);
            bool exact=actual.size()==current.size() && tab.SelectedItem()==selected;
            if(exact)for(size_t i=0;i<actual.size();++i)if(actual[i].item!=current[i]){exact=false;break;}
            if(!exact){ok=false;break;}
            auto order=IdentityOrder(current.size());ApplyIndexMove(order,{from,to});
            PendingTabOrder single{newGroupId,from,std::move(order),true};
            if(!TryApplyContiguousOrder(record,tab,actual,single)){ok=false;break;}
            touched=true;
            auto item=current[from];current.erase(current.begin()+from);current.insert(current.begin()+to,item);
            auto after=SnapshotTabs(*record,tab);
            exact=after.size()==current.size() && tab.SelectedItem()==selected;
            if(exact)for(size_t i=0;i<after.size();++i)if(after[i].item!=current[i]){exact=false;break;}
            if(!exact||record->nativeAutoDisabled){ok=false;break;}++moves;
        }
    }catch(...) {
        ok=false;record->nativeAutoDisabled=true;
        ETG_LOG(L"ETG persist: order restore stopped 0x%08X",unsigned(winrt::to_hresult()));
    }
    if(touched){record->nativeLayoutBefore=baseline;record->nativeLayoutPending=true;}
    bool partial=false;
    for(auto& group:record->groups)if(std::find(claimed.begin(),claimed.end(),group.savedId)!=claimed.end()){
        group.savePartial|=!ok;partial|=group.savePartial;
    }
    record->persistStatus=ok?(partial?L"Some folders unavailable; saved group retained":L"Restored saved groups"):L"Groups restored; native order not fully restored";
    record->restoreNotice=partial||!ok;record->chipSignature.clear();
    ETG_LOG(L"ETG persist: restored independent groups=%u members=%u moves=%u order=%d partial=%d",
        unsigned(entries.size()),unsigned(std::count(assigned.begin(),assigned.end(),true)),moves,int(ok),int(partial));
    ScheduleVisualRefresh(record);return true;
}

bool SamePaths(std::vector<std::wstring> const& a,std::vector<std::wstring> const& b) {
    if(a.size()!=b.size())return false;
    for(size_t i=0;i<a.size();++i)if(!SameLocation(a[i],b[i]))return false;
    return true;
}

// A resolved path is cached by the same native item identity used by the
// group model, not by its title or position. A changed title invalidates
// an old unresolved observation. A full native path is also safe evidence.
bool IsAbsoluteLocation(std::wstring const& path) {
    return (path.size()>=3 && path[1]==L':' && (path[2]==L'\\'||path[2]==L'/')) ||
        (path.size()>2 && path[0]==L'\\' && path[1]==L'\\') || path.rfind(L"::{",0)==0;
}

std::wstring UniqueLocation(TabLocationEvidence const& e,ShellWindowLocations const& shell) {
    std::wstring path;
    bool unresolved=false;
    for(auto const& t:shell.tabs)if(NameMatches(e,t)) {
        if(t.path.empty()){unresolved=true;continue;}
        if(path.empty())path=t.path;
        else if(!SameLocation(path,t.path))return {};
    }
    return unresolved?std::wstring{}:path;
}

std::vector<std::wstring> ObserveGroupLocations(HeaderRecord& record,c::TabView const& tab,
    std::vector<NativeVisual> const& visuals,std::shared_ptr<const ShellLocationSnapshot> const& snap,
    bool& complete) {
    std::vector<std::wstring> paths(visuals.size());
    complete=false;
    std::vector<TabLocationEvidence> evidence;
    for(auto const& v:visuals)evidence.push_back(ReadTabEvidence(record,tab,v));

    HWND root=record.persistInteractionRoot?record.persistInteractionRoot:record.persistRoot;
    ShellWindowLocations const* shell=nullptr;
    if(snap && snap->tick && GetTickCount64()-snap->tick<=3000) {
        // User-initiated group actions already identify the actual foreground
        // Explorer root. Do not require every unrelated tab to match first.
        if(root && IsWindow(root))for(auto const& w:snap->windows)if(w.root==root){shell=&w;break;}
        if(!shell && !root) {
            std::vector<std::wstring> exact;
            ShellWindowLocations const* matched=nullptr;
            if(ResolveWindowLocations(record,tab,visuals,*snap,exact,matched)) {
                shell=matched;paths=std::move(exact);root=matched->root;complete=true;
            }
        }
    }
    if(root && IsWindow(root))record.persistRoot=root;
    auto selected=tab.SelectedItem();
    if(shell) {
        // Only associate an active HWND with a native selected item after
        // the same pair is observed in two separate Shell polls.
        if(record.persistActiveItem.get()!=selected||record.persistActive!=shell->active||
           record.persistCandidateRoot!=shell->root) {
            record.persistActiveItem=winrt::make_weak(selected);record.persistActive=shell->active;
            record.persistCandidateRoot=shell->root;record.persistActiveStable=0;record.persistActiveTick=0;
        }
        if(record.persistActiveTick!=snap->tick){record.persistActiveTick=snap->tick;++record.persistActiveStable;}
        if(record.persistActiveStable>=2 && shell->active && selected) {
            auto active=std::find_if(shell->tabs.begin(),shell->tabs.end(),[&](auto const& t){return t.hwnd==shell->active;});
            auto it=std::find_if(visuals.begin(),visuals.end(),[&](auto const& v){return v.item==selected;});
            if(active!=shell->tabs.end()&&it!=visuals.end()&&NameMatches(evidence[size_t(it-visuals.begin())],*active)) {
                auto& bindings=record.persistBindings;
                bindings.erase(std::remove_if(bindings.begin(),bindings.end(),[&](auto const& b){
                    return !b.item.get()||b.item.get()==selected||b.hwnd==shell->active;
                }),bindings.end());
                bindings.push_back({winrt::make_weak(selected),shell->active});
            }
        }
        for(size_t i=0;i<visuals.size();++i) {
            auto& e=evidence[i];
            for(auto const& b:record.persistBindings)if(b.item.get()==visuals[i].item) {
                auto known=std::find_if(shell->tabs.begin(),shell->tabs.end(),[&](auto const& t){return t.hwnd==b.hwnd;});
                if(known!=shell->tabs.end()&&!known->path.empty()&&NameMatches(e,*known))paths[i]=known->path;
                break;
            }
            if(paths[i].empty()) {
                // A full path hint must agree with Shell, while name-only
                // matching must be unique in location, not HWND (duplicates
                // of the identical folder are legitimate).
                paths[i]=UniqueLocation(e,*shell);
                if(!shell->complete && paths[i].size()) {
                    // Partial COM observations can establish a unique name
                    // only if the native name is unique in this window.
                    size_t matchingNative=0;
                    for(auto const& other:evidence) {
                        bool same=false;
                        for(auto const& n:e.names)for(auto const& o:other.names)
                            if(SameLocation(n,o))same=true;
                        if(same)++matchingNative;
                    }
                    if(matchingNative>1 && !SameLocation(e.hint,paths[i]))paths[i].clear();
                }
            }
        }
        complete=shell->complete && shell->tabs.size()==visuals.size() &&
            std::all_of(paths.begin(),paths.end(),[](auto const& p){return !p.empty();});
    }
    // Absolute paths from the native tab itself need no Shell lookup.
    for(size_t i=0;i<visuals.size();++i) {
        auto const& e=evidence[i];
        if(paths[i].empty()&&IsAbsoluteLocation(e.hint))paths[i]=e.hint;
        if(paths[i].empty())for(auto const& name:e.names)if(IsAbsoluteLocation(name)){paths[i]=name;break;}
    }
    auto& cache=record.persistLocations;
    for(size_t i=0;i<visuals.size();++i) {
        auto title=MemberName(record,tab,visuals[i].item);
        auto it=std::find_if(cache.begin(),cache.end(),[&](auto const& c){return c.item.get()==visuals[i].item;});
        if(paths[i].empty() && it!=cache.end() && title==it->title)paths[i]=it->path;
        if(!paths[i].empty()) {
            if(it==cache.end())cache.push_back({winrt::make_weak(visuals[i].item),title,paths[i]});
            else {it->title=title;it->path=paths[i];}
        } else if(it!=cache.end() && title!=it->title)cache.erase(it);
    }
    cache.erase(std::remove_if(cache.begin(),cache.end(),[&](auto const& c){
        auto item=c.item.get();
        return !item||std::none_of(visuals.begin(),visuals.end(),[&](auto const& v){return v.item==item;});
    }),cache.end());
    return paths;
}

bool SameMembershipShape(SavedLayout const& a,SavedLayout const& b) {
    if(a.tabs.size()!=b.tabs.size())return false;
    for(size_t i=0;i<a.tabs.size();++i)if(a.tabs[i].group!=b.tabs[i].group)return false;
    return true;
}

void SaveLiveGroups(std::shared_ptr<HeaderRecord> const& record,c::TabView const& tab,
                    std::vector<NativeVisual> const& visuals) noexcept {
    try {
        if(!GroupsActive()||!tab.XamlRoot()||record->closeJob||record->nativeAutoBusy||
           record->groupBatchBusy||record->nativeOrderProbe||record->dragGroup)return;
        // Ungroup releases ownership but retains the independent saved record.
        for(auto const& id:record->releaseSavedIds){ReleaseClaim(record,id);record->persistLast.erase(id);}
        record->releaseSavedIds.clear();
        if(record->groups.empty()){record->persistDirty=false;return;}
        if(visuals.empty())return;
        std::shared_ptr<const ShellLocationSnapshot> snap;
        bool ready=false;
        {std::lock_guard<std::mutex> lock(g_persistLock);snap=g_locations;ready=g_storeReady;}
        bool complete=false;
        auto paths=ObserveGroupLocations(*record,tab,visuals,snap,complete);
        if(record->persistWindowId.empty())record->persistWindowId=NewLayoutId();
        if(record->persistWindowId.empty())return;
        // Closing a whole native window can produce transient partial tab
        // collections. Background structural changes require two complete
        // snapshots; explicit membership changes are captured immediately.
        if(complete) {
            if(!SamePaths(record->persistPaths,paths)){
                record->persistPaths=paths;record->persistPathStable=0;record->persistPathTick=0;
            }
            if(snap&&record->persistPathTick!=snap->tick){record->persistPathTick=snap->tick;++record->persistPathStable;}
        } else record->persistPathStable=0;
        unsigned resolved=0,members=0;bool queued=false;
        std::vector<uint64_t> closed;
        for(auto& group:record->groups) {
            if(group.savePartial&&!group.saveDirty) {
                if(group.members.empty()&&complete&&record->persistPathStable>=2) {
                    ReleaseClaim(record,group.savedId);record->persistLast.erase(group.savedId);closed.push_back(group.id);
                }
                continue;
            }
            // An explicit edit of a partially restored group creates an
            // independent copy. Never overwrite missing/unavailable saved tabs.
            if(group.savePartial&&group.saveDirty) {
                auto fresh=NewLayoutId();if(fresh.empty())continue;
                ReleaseClaim(record,group.savedId);record->persistLast.erase(group.savedId);
                group.savedId=std::move(fresh);group.savePartial=false;
            }
            if(group.savedId.empty())group.savedId=NewLayoutId();
            if(group.savedId.empty()||!ClaimLayout(record,group.savedId,record->persistRoot))continue;
            auto saved=CaptureGroupLayout(*record,tab,group,visuals,paths);
            if(!ValidLayout(saved))continue;
            auto it=record->persistLast.find(group.savedId);
            auto count=SavedMemberCount(saved);
            auto known=ResolvedMemberCount(saved);
            // The last native member closing makes the saved group dormant.
            // The explicit Remove tab action, however, may leave an empty group.
            if(!count&&!group.saveDirty&&it!=record->persistLast.end()&&SavedMemberCount(it->second)) {
                if(complete&&record->persistPathStable>=2) {
                    ReleaseClaim(record,group.savedId);record->persistLast.erase(it);closed.push_back(group.id);
                }
                continue;
            }
            members+=unsigned(count);resolved+=unsigned(known);
            bool structural=it==record->persistLast.end()||!SameMembershipShape(it->second,saved);
            if(structural&&!group.saveDirty&&it!=record->persistLast.end()&&(!complete||record->persistPathStable<2))continue;
            if(it==record->persistLast.end()||!SameLayout(it->second,saved)) {
                if(group.saveDirty)record->restoreNotice=false;
                QueueLayoutChange({saved,false});record->persistLast[group.savedId]=saved;queued=true;
                ETG_LOG(L"ETG persist: queued independent group=%ls members=%u resolved=%u",
                    group.name.c_str(),unsigned(count),unsigned(known));
            }
            group.saveDirty=false;
        }
        if(!closed.empty()) {
            auto& groups=record->groups;
            groups.erase(std::remove_if(groups.begin(),groups.end(),[&](auto const& g){
                return std::find(closed.begin(),closed.end(),g.id)!=closed.end();
            }),groups.end());record->chipSignature.clear();ScheduleVisualRefresh(record);
        }
        if(record->persistLastResolved!=resolved) {
            record->persistLastResolved=resolved;
            ETG_LOG(L"ETG persist: group folders resolved=%u/%u native=%u complete=%d",
                resolved,members,unsigned(visuals.size()),int(complete));
        }
        record->persistDirty=std::any_of(record->groups.begin(),record->groups.end(),[](auto const& g){return g.saveDirty;});
        if(queued&&!record->restoreNotice)record->persistStatus=ready?L"Saving groups...":L"Groups queued; checking local storage";
    }catch(...){ETG_LOG(L"ETG persist: saving groups failed 0x%08X",unsigned(winrt::to_hresult()));}
}

void FinishManualRestore(std::shared_ptr<HeaderRecord> const& record,bool applied,bool stopAll=false) {
    if(!applied&&!record->manualId.empty())ReleaseClaim(record,record->manualId);
    if(record->restoreJob&&!record->restoreJob->result.load())record->restoreJob->cancelled.store(true);
    record->restoreJob.reset();record->manualId.clear();
    if(stopAll)record->manualQueue.clear();
    if(record->manualQueue.empty()){record->manualRoot=nullptr;return;}
    record->manualId=record->manualQueue.front();record->manualQueue.erase(record->manualQueue.begin());
    record->manualDeadline=GetTickCount64()+180000;
    record->persistPathStable=0;record->persistPathTick=0;
}

void StartGroupRestore(std::shared_ptr<HeaderRecord> const& record,std::vector<std::wstring> ids) {
    if(record->closeJob||!record->manualId.empty()||ids.empty())return;
    auto root=ExplorerOwner(GetForegroundWindow());
    if(!root)return;
    ids.erase(std::remove_if(ids.begin(),ids.end(),[&](auto const& id){
        return GroupIsLive(*record,id)||GroupClaimed(id,record);
    }),ids.end());
    if(ids.empty())return;
    record->autoRestoreSuppressed=true;record->restoreNotice=false;
    record->manualRoot=root;record->persistInteractionRoot=root;
    record->manualQueue=std::move(ids);
    record->manualId=record->manualQueue.front();record->manualQueue.erase(record->manualQueue.begin());
    record->manualDeadline=GetTickCount64()+180000;
    record->persistStatus=L"Checking saved group locations...";
    record->persistPathStable=0;record->persistPathTick=0;
}

// Match actual item identities, never tab titles or positions alone. Native
// close/add transitions may only remove/insert the single requested item.
template<class T>
bool ExactRemoval(std::vector<T> const& before,std::vector<T> const& after,size_t removed) {
    if(removed>=before.size()||after.empty()||after.size()+1!=before.size())return false;
    for(size_t i=0,j=0;i<before.size();++i)if(i!=removed&&before[i]!=after[j++])return false;
    return true;
}
template<class T>
size_t ExactInsertion(std::vector<T> const& before,std::vector<T> const& after) {
    if(after.size()!=before.size()+1)return kNoSlot;
    size_t found=kNoSlot;
    for(size_t i=0;i<after.size();++i) {
        if(std::find(before.begin(),before.end(),after[i])!=before.end())continue;
        if(found!=kNoSlot)return kNoSlot;
        found=i;
    }
    if(found==kNoSlot)return kNoSlot;
    for(size_t i=0,j=0;i<after.size();++i)if(i!=found&&after[i]!=before[j++])return kNoSlot;
    return found;
}
bool CoversGroupPaths(SavedLayout const& saved,std::vector<std::wstring> const& current) {
    std::vector<bool> used(saved.tabs.size(),false);
    for(auto const& path:current) {
        size_t i=0;
        for(;i<saved.tabs.size();++i)if(!used[i]&&saved.tabs[i].group&&SameLocation(saved.tabs[i].location,path))break;
        if(i==saved.tabs.size())return false;
        used[i]=true;
    }
    return !current.empty();
}

std::vector<Inspectable> CloseItems(std::vector<NativeVisual> const& visuals) {
    std::vector<Inspectable> items;
    for(auto const& v:visuals)items.push_back(v.item);
    return items;
}
std::vector<Inspectable> ExpectedCloseItems(GroupCloseJob const& job) {
    std::vector<Inspectable> items;
    for(auto const& w:job.expected)items.push_back(w.get());
    return items;
}
void CaptureCloseItems(GroupCloseJob& job,std::vector<NativeVisual> const& visuals) {
    job.expected.clear();
    for(auto const& v:visuals)job.expected.push_back(winrt::make_weak(v.item));
}

// Invoke the actual native button associated with the verified data item.
// No synthetic keystrokes, guessed WM_COMMAND close IDs, or item-vector deletes.
bool InvokeNativeTabButton(c::Button const& button) {
    if(!button||!button.IsEnabled()||!button.XamlRoot())return false;
    auto peer=x::Automation::Peers::FrameworkElementAutomationPeer::CreatePeerForElement(button);
    if(!peer)return false;
    auto invoke=peer.GetPattern(x::Automation::Peers::PatternInterface::Invoke)
        .try_as<x::Automation::Provider::IInvokeProvider>();
    if(!invoke)return false;
    invoke.Invoke();return true;
}

void FinishCloseGroup(std::shared_ptr<HeaderRecord> const& record,bool success,std::wstring const& reason) {
    auto job=std::move(record->closeJob);
    if(!job)return;
    auto group=FindGroup(*record,job->group);
    std::wstring name=group?group->name:L"Group";
    if(success) {
        if(group) {
            auto id=group->savedId;
            auto& groups=record->groups;
            groups.erase(std::remove_if(groups.begin(),groups.end(),[&](auto const& g){return g.id==job->group;}),groups.end());
            ReleaseClaim(record,id);record->persistLast.erase(id);
        }
        record->autoRestoreSuppressed=true;
        record->persistStatus=L"Group closed; saved group available";
        ETG_LOG(L"ETG close: saved group closed members=%u",unsigned(job->targets.size()));
    } else {
        if(group) {
            if(job->expanded)group->collapsed=job->originalCollapsed;
            // A native request may complete late. Protect the full committed
            // record even after a failed/partial close, never save the subset.
            if(job->issuedClose){group->savePartial=true;group->saveDirty=false;}
        }
        record->persistStatus=L"Close group stopped: "+reason;
        ETG_LOG(L"ETG close: stopped closed=%u reason=%ls",unsigned(job->next),reason.c_str());
        if(GroupsActive()&&ExplorerOwner(GetForegroundWindow())==job->root) {
            auto message=L"Could not finish closing \""+name+L"\". "+reason+L".";
            if(job->issuedClose)message+=L" The full saved group is retained.";
            MessageBoxW(job->root,message.c_str(),L"Close group",MB_OK|MB_ICONINFORMATION);
        }
    }
    record->restoreNotice=!success;record->chipSignature.clear();
    record->persistDirty=std::any_of(record->groups.begin(),record->groups.end(),[](auto const& g){return g.saveDirty;});
    record->persistPathStable=0;record->persistPathTick=0;
    ScheduleVisualRefresh(record);
}

void StartCloseGroup(std::shared_ptr<HeaderRecord> const& record,uint64_t id) {
    if(!GroupsActive()||record->closeJob||!record->manualId.empty()||record->nativeAutoBusy||
       record->groupBatchBusy||record->nativeOrderProbe||record->nativeOrderProbeReady||record->dragGroup||
       record->pendingOrderGroup||record->pendingBlockGroup||!record->nativeAutoExpected.empty())return;
    auto group=FindGroup(*record,id);auto tab=record->tab.get();
    auto root=ExplorerOwner(GetForegroundWindow());
    if(!group||!tab||!root||group->members.empty()||(record->persistRoot&&record->persistRoot!=root))return;
    PruneGroups(*record,tab);
    auto visuals=SnapshotTabs(*record,tab);
    if(visuals.empty()||visuals.size()>kMaxSavedTabs)return;
    auto job=std::make_shared<GroupCloseJob>();
    job->group=id;job->root=root;job->originalCollapsed=group->collapsed;
    job->notBefore=GetTickCount64();job->deadline=job->notBefore+12000;
    CaptureCloseItems(*job,visuals);
    for(auto it=visuals.rbegin();it!=visuals.rend();++it)if(it->groupId==id)
        job->targets.push_back({winrt::make_weak(it->item),{}});
    if(job->targets.empty()||job->targets.size()!=group->members.size())return;
    record->persistInteractionRoot=root;record->autoRestoreSuppressed=true;
    record->persistStatus=L"Saving group before closing...";record->restoreNotice=true;
    record->closeJob=std::move(job);
    ETG_LOG(L"ETG close: requested group=%llu tabs=%u",static_cast<unsigned long long>(id),unsigned(record->closeJob->targets.size()));
}

void CloseGroupTick(std::shared_ptr<HeaderRecord> const& record,c::TabView const& tab) noexcept {
    auto job=record->closeJob;
    if(!job)return;
    try {
        auto fail=[&](std::wstring const& why){FinishCloseGroup(record,false,why);};
        auto now=GetTickCount64();
        auto resetDeadline=[&](){job->deadline=GetTickCount64()+12000;job->notBefore=GetTickCount64();};
        auto group=FindGroup(*record,job->group);
        if(!group||!tab.XamlRoot()||ExplorerOwner(GetForegroundWindow())!=job->root||
           record->nativeAutoBusy||record->groupBatchBusy||record->nativeOrderProbe||record->nativeOrderProbeReady||
           record->dragGroup||record->pendingOrderGroup||record->pendingBlockGroup) {
            fail(L"Explorer window or group changed");return;
        }
        if(now>job->deadline){fail(L"Native tab operation or saved locations could not be verified");return;}
        auto visuals=SnapshotTabs(*record,tab);
        auto actual=CloseItems(visuals);auto expected=ExpectedCloseItems(*job);
        using Phase=GroupCloseJob::Phase;
        if(job->phase==Phase::WaitAdd) {
            if(actual==expected)return;
            auto inserted=ExactInsertion(expected,actual);
            if(inserted==kNoSlot||visuals[inserted].groupId){fail(L"Replacement tab could not be verified");return;}
            CaptureCloseItems(*job,visuals);
            job->phase=Phase::CloseNext;resetDeadline();
            // Explorer selects its new native tab. No group membership is
            // assigned to that tab, and it is never a close target.
            return;
        }
        if(job->phase==Phase::WaitRemove) {
            if(actual==expected)return;
            if(!ExactRemoval(expected,actual,job->pendingIndex)){fail(L"Unexpected native tab change");return;}
            CaptureCloseItems(*job,visuals);
            ++job->next;
            if(job->next==job->targets.size()){FinishCloseGroup(record,true,L"");return;}
            job->phase=Phase::CloseNext;resetDeadline();
            // Fresh Shell snapshot after the actual native removal is needed
            // before the next target can be verified.
            return;
        }
        if(actual!=expected){fail(L"Tabs changed while closing was pending");return;}
        // Any group changes or target reassignment also invalidate the job.
        if(size_t(std::count_if(visuals.begin(),visuals.end(),[&](auto const& v){return v.groupId==job->group;}))!=
           job->targets.size()-job->next) {
            fail(L"Group membership changed");return;
        }
        for(size_t i=job->next;i<job->targets.size();++i) {
            auto item=job->targets[i].item.get();
            if(!item||std::none_of(visuals.begin(),visuals.end(),[&](auto const& v){return v.item==item&&v.groupId==job->group;})){
                fail(L"Group membership changed");return;
            }
        }
        if(job->phase==Phase::WaitSave) {
            bool committed=false;
            {
                std::lock_guard<std::mutex> lock(g_persistLock);
                committed=g_storeReady&&std::any_of(g_savedLayouts.begin(),g_savedLayouts.end(),
                    [&](auto const& s){return SameLayout(s,job->saved);});
            }
            if(!committed)return;
            record->persistStatus=L"Closing group...";
            // Keep the original collapsed flag in the durable record, but
            // temporarily reveal native controls so the close buttons exist.
            group->collapsed=false;job->expanded=true;record->chipSignature.clear();
            ScheduleVisualRefresh(record);
            if(job->targets.size()==visuals.size()) {
                auto host=FindNamedVisual(tab,L"TabContainerGrid",7);
                auto add=FindNamedVisual(host,L"AddButton",8).try_as<c::Button>();
                if(!add||!InvokeNativeTabButton(add)){fail(L"Could not create a tab to keep Explorer open");return;}
                job->phase=Phase::WaitAdd;resetDeadline();return;
            }
            job->phase=Phase::CloseNext;resetDeadline();return;
        }
        std::shared_ptr<const ShellLocationSnapshot> snap;
        {std::lock_guard<std::mutex> lock(g_persistLock);snap=g_locations;}
        if(!snap||!snap->tick||snap->tick<job->notBefore||now-snap->tick>3000)return;
        std::vector<std::wstring> paths;ShellWindowLocations const* window=nullptr;
        if(!ResolveWindowLocations(*record,tab,visuals,*snap,paths,window)||!window||window->root!=job->root)return;
        if(job->phase==Phase::Prepare) {
            std::vector<std::wstring> memberPaths;
            for(auto& target:job->targets) {
                auto item=target.item.get();
                auto where=std::find_if(visuals.begin(),visuals.end(),[&](auto const& v){return v.item==item;});
                if(where==visuals.end())return;
                target.path=paths[size_t(where-visuals.begin())];
                if(!IsAbsoluteLocation(target.path)){fail(L"A group folder is not restorable");return;}
                memberPaths.push_back(target.path);
            }
            if(group->savePartial&&!group->saveDirty) {
                auto old=record->persistLast.find(group->savedId);
                if(old==record->persistLast.end()||!CoversGroupPaths(old->second,memberPaths)){
                    fail(L"Some open folders are not in the saved group");return;
                }
                job->saved=old->second;
            } else {
                if(group->savePartial) {
                    auto fresh=NewLayoutId();
                    if(fresh.empty()||!ClaimLayout(record,fresh,job->root)){fail(L"Could not save the group");return;}
                    ReleaseClaim(record,group->savedId);record->persistLast.erase(group->savedId);
                    group->savedId=std::move(fresh);group->savePartial=false;
                }
                if(group->savedId.empty())group->savedId=NewLayoutId();
                if(record->persistWindowId.empty())record->persistWindowId=NewLayoutId();
                if(group->savedId.empty()||record->persistWindowId.empty()||!ClaimLayout(record,group->savedId,job->root)) {
                    fail(L"Could not save the group");return;
                }
                job->saved=CaptureGroupLayout(*record,tab,*group,visuals,paths);
                job->saved.groups.front().collapsed=job->originalCollapsed;
            }
            if(!ValidLayout(job->saved)||!CoversGroupPaths(job->saved,memberPaths)){
                fail(L"Group content could not be saved safely");return;
            }
            QueueLayoutChange({job->saved,false});record->persistLast[group->savedId]=job->saved;
            group->saveDirty=false;job->phase=Phase::WaitSave;resetDeadline();return;
        }
        // Verify the remaining targets still point to their saved locations,
        // including after selection changes or an intervening native close.
        for(size_t i=job->next;i<job->targets.size();++i){
            auto item=job->targets[i].item.get();
            auto where=std::find_if(visuals.begin(),visuals.end(),[&](auto const& v){return v.item==item;});
            if(where==visuals.end()||!SameLocation(paths[size_t(where-visuals.begin())],job->targets[i].path)){
                fail(L"A group folder changed after saving");return;
            }
        }
        if(visuals.size()<2||std::none_of(visuals.begin(),visuals.end(),[&](auto const& v){return v.groupId!=job->group;})){
            fail(L"No other tab is available to keep Explorer open");return;
        }
        auto target=job->targets[job->next].item.get();
        auto where=std::find_if(visuals.begin(),visuals.end(),[&](auto const& v){return v.item==target;});
        if(where==visuals.end()||where->groupId!=job->group)return;
        auto container=tab.ContainerFromItem(target).try_as<c::TabViewItem>();
        if(container&&container.IsClosable()) {
            auto close=FindNamedVisual(container,L"CloseButton",8).try_as<c::Button>();
            if(!close)close=FindNamedVisual(container,L"PART_CloseButton",8).try_as<c::Button>();
            if(close&&close.IsEnabled()&&close.XamlRoot()) {
                job->pendingIndex=size_t(where-visuals.begin());
                bool previouslyIssued=job->issuedClose;
                job->issuedClose=true;job->phase=Phase::WaitRemove;resetDeadline();
                if(InvokeNativeTabButton(close))return;
                // Returning false means no Invoke request was issued. A
                // compact background tab may become invokable when selected.
                job->issuedClose=previouslyIssued;job->phase=Phase::CloseNext;
            }
        }
        // An unrealized/compact native tab may only expose the close button
        // when selected. Select the verified target, then wait for fresh
        // native layout and location evidence; never blindly close selection.
        if(tab.SelectedItem()!=target){tab.SelectedItem(target);resetDeadline();return;}
        fail(L"Native tab close button could not be found");
    }catch(...){
        ETG_LOG(L"ETG close: exception 0x%08X",unsigned(winrt::to_hresult()));
        try{FinishCloseGroup(record,false,L"Native tab operation failed");}catch(...){}
    }
}

void RefreshCommandBar(std::shared_ptr<HeaderRecord> const& record) noexcept;

void PersistenceTick(std::shared_ptr<HeaderRecord> const& record) noexcept {
    try {
        if(!GroupsActive())return;
        auto tab=record->tab.get();auto header=record->header.get();
        if(!tab||!header||!tab.XamlRoot()||tab.TabStripHeader()!=header.as<Inspectable>())return;
        if(record->autoProbeActive && (record->closeJob||!record->manualId.empty()||
            !record->groups.empty()||record->autoRestoreSuppressed||record->nativeOrderProbe||
            record->nativeOrderProbeReady||record->dragGroup))
            FinishAutoProbe(*record,tab,false);
        if(record->closeJob) {
            if(!record->visualPending||GetTickCount64()>record->closeJob->deadline)CloseGroupTick(record,tab);
            return;
        }
        if(record->nativeAutoBusy||record->groupBatchBusy||record->nativeOrderProbe||
            record->nativeOrderProbeReady||record->dragGroup||record->visualPending)return;
        RefreshCommandBar(record);
        PruneGroups(*record,tab);
        auto visuals=SnapshotTabs(*record,tab);
        // Never replace or resave unrelated groups while restoring one.
        if(record->manualId.empty())SaveLiveGroups(record,tab,visuals);
        else if(record->persistDirty) {
            // Explicit user edits during a manual restore cancel further
            // reopening rather than assigning a competing set of tabs.
            record->persistStatus=L"Restore paused: groups changed";record->restoreNotice=true;
            FinishManualRestore(record,false,true);SaveLiveGroups(record,tab,visuals);return;
        }
        if(record->manualId.empty()&&(!record->groups.empty()||record->autoRestoreSuppressed))return;
        std::shared_ptr<const ShellLocationSnapshot> snap;
        std::vector<SavedLayout> saved;
        bool ready=false;
        {std::lock_guard<std::mutex> lock(g_persistLock);snap=g_locations;saved=g_savedLayouts;ready=g_storeReady;}
        if(!ready){record->persistStatus=L"Saved group storage unavailable";return;}
        if(!record->manualId.empty()&&GetTickCount64()>record->manualDeadline) {
            record->persistStatus=L"Saved groups retained; locations could not be verified";record->restoreNotice=true;
            FinishManualRestore(record,false,true);return;
        }
        if(record->autoProbeActive&&GetTickCount64()>record->autoProbeDeadline)
            FinishAutoProbe(*record,tab,true);
        if(!snap||!snap->tick||GetTickCount64()-snap->tick>3000)return;
        if(record->restoreJob&&!record->restoreJob->result.load())return;
        const bool automatic=record->manualId.empty();
        if(automatic)saved=CompleteAutoContexts(saved);
        if(record->autoProbeActive&&!AutoProbeStillValid(*record,tab,visuals,*snap))return;
        std::vector<std::wstring> paths;ShellWindowLocations const* window=nullptr;
        size_t ambiguousRow=kNoSlot;
        if(!ResolveWindowLocations(*record,tab,visuals,*snap,paths,window,&ambiguousRow)) {
            record->persistPathStable=0;record->persistPathTick=0;record->autoPathsSince=0;
            if(automatic&&window&&ambiguousRow!=kNoSlot) {
                if(StepAutoProbe(record,tab,visuals,*snap,*window,ambiguousRow,saved))return;
                if(record->autoProbeActive)FinishAutoProbe(*record,tab,true);
            }
            if(record->persistStatus!=L"Waiting for reliable tab locations") {
                record->persistStatus=L"Waiting for reliable tab locations";
                ETG_LOG(L"ETG persist: location match deferred (native tabs=%u shell windows=%u)",
                    unsigned(visuals.size()),unsigned(snap->windows.size()));
                if(automatic&&window&&ambiguousRow!=kNoSlot)
                    ETG_LOG(L"ETG persist: duplicate-title context verified=%d",
                        int(HasUniqueAutoProbeContext(record,*snap,*window,saved)));
            }
            return;
        }
        if(!SamePaths(record->persistPaths,paths)){
            record->persistPaths=paths;record->persistPathStable=0;record->persistPathTick=0;
        }
        if(record->persistPathTick!=snap->tick){record->persistPathTick=snap->tick;++record->persistPathStable;}
        if(!record->autoPathsSince||record->persistPathStable==1)record->autoPathsSince=GetTickCount64();
        if(record->persistPathStable<2)return;
        if(automatic&&GetTickCount64()-record->autoPathsSince<3000)return;
        if(!record->manualId.empty()) {
            auto found=std::find_if(saved.begin(),saved.end(),[&](auto const& l){return l.id==record->manualId;});
            if(found==saved.end()||window->root!=record->manualRoot||GroupIsLive(*record,record->manualId)||
               GroupClaimed(record->manualId,record)) {
                record->persistStatus=L"Saved group unavailable or already open";
                FinishManualRestore(record,false);return;
            }
            if(!LiveRestoreRoot(window->root)){
                record->persistStatus=L"Restore stopped: Explorer window changed";record->restoreNotice=true;
                FinishManualRestore(record,false,true);return;
            }
            std::vector<uint64_t> membership;for(auto const& v:visuals)membership.push_back(v.groupId);
            auto plan=PlanIndependentRestore(*found,paths,membership);
            if(!plan.valid) {
                record->persistStatus=L"Restore skipped: ambiguous duplicate tabs";record->restoreNotice=true;
                FinishManualRestore(record,false,true);return;
            }
            if(record->restoreJob||plan.missing.empty()) {
                bool partial=plan.unresolved||!plan.missing.empty()||
                    (record->restoreJob&&record->restoreJob->result.load()!=1);
                const bool applied=ApplyRestoredGroups(record,tab,visuals,{{*found,plan,partial}},false);
                if(!applied){record->persistStatus=L"Saved group retained; restore incomplete";record->restoreNotice=true;}
                FinishManualRestore(record,applied,!applied);return;
            }
            if(plan.missing.size()>32||!ClaimLayout(record,found->id,window->root)) {
                record->persistStatus=L"Restore cancelled; too many missing tabs or group in use";record->restoreNotice=true;
                FinishManualRestore(record,false,true);return;
            }
            auto job=std::make_shared<RestoreJob>();job->root=window->root;job->missing=std::move(plan.missing);
            for(auto const& t:window->tabs){job->expected.push_back(t.hwnd);job->expectedPaths.push_back({t.hwnd,t.path});}
            record->restoreJob=job;record->manualDeadline=GetTickCount64()+180000;
            record->persistStatus=L"Restoring missing group tabs...";
            {std::lock_guard<std::mutex> lock(g_persistLock);g_restoreJobs.push_back(job);}
            return;
        }
        // The history mod restores native tabs, not group metadata.
        // Reattach complete groups by their verified full folder paths,
        // regardless of unrelated tabs or independent context snapshots.
        std::vector<GroupRestoreEntry> matches;
        bool ambiguous=false;
        std::vector<bool> assigned(paths.size(),false);
        unsigned memberFallback=0;
        for(auto const& l:saved) {
            if(!SavedMemberCount(l)||l.groups.size()!=1)continue;
            auto plan=PlanRestore(l,paths,false);
            if(!plan.valid) {
                plan=PlanAutoMembers(l,paths);
                if(plan.valid)++memberFallback;
            }
            if(!plan.valid)continue;
            if(GroupClaimed(l.id,record)){ambiguous=true;break;}
            for(size_t i=0;i<l.tabs.size();++i)if(l.tabs[i].group) {
                auto index=plan.mapping[i];
                if(index>=paths.size()||assigned[index]){ambiguous=true;break;}
                assigned[index]=true;
            }
            if(ambiguous)break;
            for(auto const& w:snap->windows)if(w.root!=window->root) {
                std::vector<std::wstring> other;
                for(auto const& t:w.tabs)other.push_back(t.path);
                if(ContainsGroupPaths(l,other)){ambiguous=true;break;}
            }
            if(ambiguous)break;
            matches.push_back({l,std::move(plan),false});
        }
        if(!matches.empty()&&!ambiguous) {
            ETG_LOG(L"ETG persist: verified automatic groups=%u member-only=%u native=%u",
                unsigned(matches.size()),memberFallback,unsigned(paths.size()));
            if(ApplyRestoredGroups(record,tab,visuals,matches,true))return;
            ambiguous=true;
        }
        auto status=ambiguous?L"Several saved groups match; choose manually":
            (saved.empty()?L"Groups will be saved automatically":L"Saved groups available");
        if(record->persistStatus!=status)
            ETG_LOG(L"ETG persist: auto grouping not applied (saved=%u matched=%u native=%u ambiguous=%d)",
                unsigned(saved.size()),unsigned(matches.size()),unsigned(paths.size()),int(ambiguous));
        FinishAutoProbe(*record,tab,true);
        record->persistStatus=ambiguous?L"Several saved groups match; choose manually":
            (saved.empty()?L"Groups will be saved automatically":L"Saved groups available");
    }catch(...){
        try{if(auto tab=record->tab.get())FinishAutoProbe(*record,tab,true);}catch(...){}
        ETG_LOG(L"ETG persist: UI snapshot failed 0x%08X",unsigned(winrt::to_hresult()));
    }
}

// Called only by the dedicated persistence STA worker. Jobs and disk I/O never
// run on a XAML dispatcher; all live identities stay on their owning UI thread.
void ServicePersistence() noexcept {
    try {
        std::shared_ptr<RestoreJob> job;
        {std::lock_guard<std::mutex> lock(g_persistLock);
            if(!g_restoreJobs.empty()){job=g_restoreJobs.front();g_restoreJobs.erase(g_restoreJobs.begin());}}
        if(job)RunRestoreJob(job);
        if(!GroupsActive())return;
        auto snap=ReadShellLocations();
        {std::lock_guard<std::mutex> lock(g_persistLock);g_locations=std::move(snap);}
        std::vector<std::shared_ptr<HeaderRecord>> records;
        {std::lock_guard<std::mutex> lock(g_headersLock);records=g_headers;}
        for(auto const& record:records) {
            if(record->persistTickQueued.exchange(true))continue;
            std::weak_ptr<HeaderRecord> weak=record;
            if(!record->queue.TryEnqueue([weak]() noexcept {
                if(auto state=weak.lock()){state->persistTickQueued.store(false);PersistenceTick(state);}
            }))record->persistTickQueued.store(false);
        }
    }catch(...){ETG_LOG(L"ETG persist: worker failed 0x%08X",unsigned(winrt::to_hresult()));}
}

DWORD WINAPI PersistenceWorker(void*) noexcept {
    HRESULT com=CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED|COINIT_DISABLE_OLE1DDE);
    if(FAILED(com))ETG_LOG(L"ETG persist: STA init failed 0x%08X",unsigned(com));
    try {
        while(SUCCEEDED(com)&&!g_stopping.load()) {
            ServicePersistence();
            DWORD result=MsgWaitForMultipleObjects(1,&g_stop,FALSE,650,QS_ALLINPUT);
            if(result==WAIT_OBJECT_0||result==WAIT_FAILED)break;
            if(result==WAIT_OBJECT_0+1) {
                MSG msg{};
                while(PeekMessageW(&msg,nullptr,0,0,PM_REMOVE)){TranslateMessage(&msg);DispatchMessageW(&msg);}
            }
        }
    }catch(...){ETG_LOG(L"ETG persist: STA worker failed 0x%08X",unsigned(winrt::to_hresult()));}
    if(SUCCEEDED(com))CoUninitialize();
    return 0;
}

// Disk writes never wait for a Shell COM call or a restore operation.
DWORD WINAPI LayoutStoreWorker(void*) noexcept {
    try {
        HANDLE events[]={g_stop,g_persistWake};
        while(!g_stopping.load()) {
            ServiceLayoutStore();
            auto result=WaitForMultipleObjects(2,events,FALSE,650);
            if(result==WAIT_OBJECT_0||result==WAIT_FAILED)break;
        }
        ServiceLayoutStore();
    }catch(...){ETG_LOG(L"ETG persist: local store worker failed 0x%08X",unsigned(winrt::to_hresult()));}
    return 0;
}

void AppendPersistenceMenu(std::shared_ptr<HeaderRecord> const& record,
    winrt::Windows::Foundation::Collections::IVector<c::MenuFlyoutItemBase> const& items) {
    std::vector<SavedLayout> saved,committed;
    std::vector<std::wstring> claimed;
    {
        std::lock_guard<std::mutex> lock(g_persistLock);
        committed=g_savedLayouts;saved=committed;
        for(auto const& change:g_layoutChanges) {
            auto it=std::find_if(saved.begin(),saved.end(),[&](auto const& l){return l.id==change.layout.id;});
            if(change.remove){if(it!=saved.end())saved.erase(it);}
            else if(it!=saved.end())*it=change.layout;
            else saved.push_back(change.layout);
        }
        for(auto const& entry:g_layoutClaims)if(IsWindow(entry.second.root)&&entry.second.record.lock()!=record)
            claimed.push_back(entry.first);
    }
    auto displayStatus=record->persistStatus;
    bool allCommitted=true,anyLive=false;size_t members=0,resolved=0;
    for(auto const& group:record->groups) {
        auto cached=record->persistLast.find(group.savedId);
        if(cached==record->persistLast.end()){allCommitted=false;continue;}
        auto const& live=cached->second;anyLive=true;
        auto it=std::find_if(saved.begin(),saved.end(),[&](auto const& l){return l.id==live.id;});
        if(it==saved.end())saved.push_back(live);else *it=live;
        allCommitted&=std::any_of(committed.begin(),committed.end(),[&](auto const& l){return SameLayout(l,live);});
        members+=SavedMemberCount(live);resolved+=ResolvedMemberCount(live);
    }
    if(!record->groups.empty()&&record->manualId.empty()&&!record->closeJob&&!record->restoreNotice) {
        if(anyLive&&allCommitted) {
            displayStatus=L"Groups saved";
            if(resolved<members)displayStatus+=L" ("+std::to_wstring(resolved)+L"/"+std::to_wstring(members)+L" folders ready)";
        } else displayStatus=L"Saving groups...";
    } else if(record->groups.empty()&&record->manualId.empty()&&!record->closeJob&&!record->restoreNotice&&!saved.empty()&&
        displayStatus==L"Groups will be saved automatically")
        displayStatus=L"Saved groups available";
    c::MenuFlyoutItem status;status.Text(winrt::hstring(displayStatus));status.IsEnabled(false);items.Append(status);
    if(saved.empty())return;

    // Keep the native group order within each saved window cohort, including
    // when groups were dragged after they were created.
    std::vector<std::wstring> cohorts;
    for(auto const& layout:saved)if(std::find(cohorts.begin(),cohorts.end(),layout.cohort)==cohorts.end())cohorts.push_back(layout.cohort);
    auto order=[&](SavedLayout const& l){
        size_t cohort=size_t(std::find(cohorts.begin(),cohorts.end(),l.cohort)-cohorts.begin());
        size_t slot=size_t(std::find_if(l.tabs.begin(),l.tabs.end(),[](auto const& t){return t.group!=0;})-l.tabs.begin());
        return std::make_pair(cohort,slot);
    };
    std::stable_sort(saved.begin(),saved.end(),[&](auto const& a,auto const& b){return order(a)<order(b);});

    c::MenuFlyoutSubItem menu;menu.Text(L"Saved groups");
    auto folder=c::SymbolIcon();folder.Symbol(c::Symbol::Folder);menu.Icon(folder);
    std::vector<std::wstring> restoreAll;
    struct Entry {SavedLayout const* layout;bool active,here,ready;};
    std::vector<Entry> entries;
    for(auto const& layout:saved) {
        if(layout.groups.size()!=1)continue;
        bool here=GroupIsLive(*record,layout.id);
        bool active=here||std::find(claimed.begin(),claimed.end(),layout.id)!=claimed.end();
        bool ready=ResolvedMemberCount(layout)!=0;
        if(!active&&ready)restoreAll.push_back(layout.id);
        entries.push_back({&layout,active,here,ready});
    }
    const bool idle=record->manualId.empty()&&!record->closeJob;
    menu.Items().Append(ActionItem(L"Restore all groups",record,[ids=restoreAll](auto const& state){
        StartGroupRestore(state,ids);
    },idle&&!restoreAll.empty()));
    menu.Items().Append(c::MenuFlyoutSeparator());
    for(auto const& entry:entries) {
        auto const& l=*entry.layout;
        auto const& g=l.groups.front();
        size_t grouped=SavedMemberCount(l),known=ResolvedMemberCount(l);
        std::wstring text=g.name+L" ("+std::to_wstring(grouped)+L" tabs";
        if(known!=grouped)text+=L", "+std::to_wstring(known)+L" ready";
        text+=L")";
        if(entry.here)text+=L" \u2713";
        else if(entry.active)text+=L" - open";
        c::MenuFlyoutSubItem sub;sub.Text(winrt::hstring(text));sub.Icon(ColorIcon(g.color));
        sub.Items().Append(ActionItem(L"Restore group",record,[id=l.id](auto const& state){
            StartGroupRestore(state,{id});
        },idle&&!entry.active&&entry.ready));
        sub.Items().Append(ActionItem(L"Delete saved group...",record,[id=l.id,name=g.name](auto const& state){
            if(!state->manualId.empty()||GroupIsLive(*state,id)||GroupClaimed(id,state))return;
            auto owner=ExplorerOwner(GetForegroundWindow());if(!owner)return;
            auto prompt=L"Permanently delete the saved group \""+name+L"\"?\nThis will not close any Explorer tabs.";
            if(MessageBoxW(owner,prompt.c_str(),L"Delete saved group",MB_YESNO|MB_ICONQUESTION|MB_DEFBUTTON2)!=IDYES)return;
            if(!GroupsActive()||GroupIsLive(*state,id)||GroupClaimed(id,state))return;
            SavedLayout gone;gone.id=id;QueueLayoutChange({gone,true});
            state->autoRestoreSuppressed=true;state->restoreNotice=false;
            state->persistStatus=L"Saved group deleted";
        },idle&&!entry.active));
        menu.Items().Append(sub);
    }
    items.Append(menu);
}

// The diagnostics discovery already identifies this exact native command bar.
// Add one AppBarButton to its PrimaryCommands (native overflow handles narrow
// windows). Do not modify the command bar template or any native command.
void RemoveCommandBarButton(HeaderRecord& record) noexcept {
    try {
        auto bar=record.commandBar.get();auto button=record.commandButton.get();
        if(button&&record.commandOpeningRegistered) {
            try {
                auto menu=button.Flyout().try_as<c::MenuFlyout>();
                if(menu){menu.Opening(record.commandOpening);menu.Hide();menu.Items().Clear();}
            }catch(...){}
        }
        if(bar&&button) {
            auto commands=bar.PrimaryCommands();uint32_t index=0;
            if(commands.IndexOf(button.as<c::ICommandBarElement>(),index))commands.RemoveAt(index);
        }
    }catch(...){}
    record.commandOpeningRegistered=false;record.commandButton={};record.commandBar={};
    try{if(auto fallback=record.button.get())fallback.Visibility(x::Visibility::Visible);}catch(...){}
}

void RefreshCommandBar(std::shared_ptr<HeaderRecord> const& record) noexcept {
    try {
        if(!GroupsActive()||!record->queue.HasThreadAccess())return;
        auto tab=record->tab.get();auto fallback=record->button.get();
        if(!tab||!fallback||!tab.XamlRoot())return;
        std::vector<c::CommandBar> bars;
        {
            std::lock_guard<std::mutex> lock(g_commandBarLock);
            for(auto it=g_commandBars.begin();it!=g_commandBars.end();) {
                if(it->thread!=GetCurrentThreadId()){++it;continue;}
                auto bar=it->bar.get();
                if(!bar){it=g_commandBars.erase(it);continue;}
                if(bar.XamlRoot()&&bar.Name()==L"FileExplorerCommandBar"&&
                    bar.Visibility()==x::Visibility::Visible&&bar.ActualWidth()>0&&
                    std::find(bars.begin(),bars.end(),bar)==bars.end())bars.push_back(bar);
                ++it;
            }
        }
        c::CommandBar target{nullptr};size_t rootMatches=0;
        auto root=tab.XamlRoot();
        for(auto const& bar:bars)if(bar.XamlRoot()==root){target=bar;++rootMatches;}
        // Explorer builds may use distinct title-bar/command-bar islands.
        // Permit only a single live TabView + named command bar on the same
        // dispatcher thread; multiple candidates are never guessed.
        if(rootMatches==0&&bars.size()==1) {
            size_t liveTabs=0;
            std::vector<std::shared_ptr<HeaderRecord>> records;
            {std::lock_guard<std::mutex> lock(g_headersLock);records=g_headers;}
            for(auto const& other:records)if(other->uiThread==record->uiThread) {
                auto t=other->tab.get();auto h=other->header.get();
                if(t&&h&&t.XamlRoot()&&t.TabStripHeader()==h.as<Inspectable>())++liveTabs;
            }
            if(liveTabs==1)target=bars.front();
        } else if(rootMatches!=1)target=nullptr;
        // Never attach a second owned command to a bar already associated
        // with another live header, even during transient tree replacement.
        if(target) {
            std::vector<std::shared_ptr<HeaderRecord>> records;
            {std::lock_guard<std::mutex> lock(g_headersLock);records=g_headers;}
            for(auto const& other:records)if(other!=record&&other->uiThread==record->uiThread&&
                other->commandBar.get()==target&&other->commandButton.get()){target=nullptr;break;}
        }
        auto current=record->commandBar.get();auto button=record->commandButton.get();
        if(target&&current==target&&button) {
            uint32_t index=0;
            if(target.PrimaryCommands().IndexOf(button.as<c::ICommandBarElement>(),index)) {
                fallback.Visibility(x::Visibility::Collapsed);return;
            }
        }
        if(current||button||record->commandOpeningRegistered)RemoveCommandBarButton(*record);
        if(!target) {
            if(fallback.Visibility()!=x::Visibility::Visible){fallback.Visibility(x::Visibility::Visible);ScheduleVisualRefresh(record);}
            return; // preserve the confirmed top-bar fallback
        }
        c::AppBarButton command;
        command.Label(L"Groups");
        c::SymbolIcon icon;icon.Symbol(c::Symbol::Folder);command.Icon(icon);
        x::Automation::AutomationProperties::SetName(command,L"Groups");
        c::ToolTipService::SetToolTip(command,winrt::box_value(winrt::hstring(L"Tab groups")));
        c::MenuFlyout menu;
        std::weak_ptr<HeaderRecord> weak=record;
        record->commandOpening=menu.Opening([weak](Inspectable const& sender,Inspectable const&) {
            if(!GroupsActive())return;
            try{if(auto state=weak.lock())BuildGroupsMenu(state,sender.as<c::MenuFlyout>());}
            catch(...){ETG_LOG(L"ETG commandbar: menu failed 0x%08X",unsigned(winrt::to_hresult()));}
        });
        record->commandOpeningRegistered=true;
        command.Flyout(menu);
        record->commandBar=winrt::make_weak(target);record->commandButton=winrt::make_weak(command);
        target.PrimaryCommands().Append(command.as<c::ICommandBarElement>());
        uint32_t index=0;
        if(!target.PrimaryCommands().IndexOf(command.as<c::ICommandBarElement>(),index)){
            RemoveCommandBarButton(*record);return;
        }
        fallback.Visibility(x::Visibility::Collapsed);
        ETG_LOG(L"ETG commandbar: Groups installed name=%ls same-root=%d thread=%lu",
            target.Name().c_str(),int(target.XamlRoot()==root),GetCurrentThreadId());
        ScheduleVisualRefresh(record);
    }catch(...) {
        RemoveCommandBarButton(*record);
        ETG_LOG(L"ETG commandbar: placement failed; tab-strip fallback retained 0x%08X",unsigned(winrt::to_hresult()));
    }
}

void ObserveCommandBar(c::CommandBar const& bar) {
    if(!bar||bar.Name()!=L"FileExplorerCommandBar"||!bar.DispatcherQueue().HasThreadAccess())return;
    DWORD thread=GetCurrentThreadId();
    {
        std::lock_guard<std::mutex> lock(g_commandBarLock);
        for(auto const& seen:g_commandBars)if(seen.thread==thread&&seen.bar.get()==bar)return;
        g_commandBars.push_back({thread,winrt::make_weak(bar)});
    }
    // Diagnostics callbacks only observe. Placement runs later on the
    // owning dispatcher, after Explorer has installed its native commands.
    std::vector<std::shared_ptr<HeaderRecord>> records;
    {std::lock_guard<std::mutex> lock(g_headersLock);records=g_headers;}
    for(auto const& record:records)if(record->uiThread==thread) {
        std::weak_ptr<HeaderRecord> weak=record;
        record->queue.TryEnqueue([weak](){if(auto state=weak.lock())RefreshCommandBar(state);});
    }
}

void ApplyGroupVisuals(std::shared_ptr<HeaderRecord> const& record) {
    if (!GroupsActive() || record->nativeAutoBusy || record->groupBatchBusy || record->nativeOrderProbe || record->dragGroup) return;
    auto tab = record->tab.get();
    auto header = record->header.get();
    if (!tab || !header || tab.TabStripHeader() != header.as<Inspectable>()) return;
    RefreshCommandBar(record);
    // SelectionChanged and TabItemsChanged can arrive in either order.
    // Inspect both on the queued visual pass, after native removal settles.
    try { ObserveNativeSelection(*record,tab); }
    catch (...) { ClearNativeCloseEvidence(*record); }
    auto previous = record->selectionBeforeChange.get();
    const bool removal = ObserveNativeClose(*record) && record->selectionBeforeChangeKnown &&
        record->nativeRemovalObserved;
    ClearNativeCloseEvidence(*record);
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
    // A closed selected tab must be absent by native identity. A removal
    // of a background tab or a selection change alone cannot trigger this.
    if (removal && (!previous || !ItemPresent(tab,previous)) &&
        std::any_of(record->groups.begin(),record->groups.end(),
            [](auto const& group){return group.collapsed && !group.members.empty();})) {
        auto selectedVisual = std::find_if(visuals.begin(),visuals.end(),[&](auto const& v) {
            return v.item==selected;
        });
        const bool hiddenOrMissing = selectedVisual==visuals.end() ||
            GroupHidden(*record,selectedVisual->groupId);
        if (hiddenOrMissing) {
            std::vector<CloseFallbackKind> candidates;
            for (auto const& v : visuals) {
                const bool visible = v.container && v.container.Visibility()==x::Visibility::Visible &&
                    !GroupHidden(*record,v.groupId);
                candidates.push_back(!visible ? CloseFallbackKind::Unavailable :
                    v.groupId ? CloseFallbackKind::Expanded : CloseFallbackKind::Ungrouped);
            }
            const auto index = PlanCloseFallback(true,hiddenOrMissing,candidates);
            if (index < visuals.size()) try {
                tab.SelectedItem(visuals[index].item);
                selected = tab.SelectedItem();
                ETG_LOG(L"ETG close: visible fallback selected=%d ungrouped=%d",
                    int(selected==visuals[index].item),int(!visuals[index].groupId));
            } catch (...) {
                selected = tab.SelectedItem(); // Retain the normal fail-open behavior.
                ETG_LOG(L"ETG close: visible fallback unavailable 0x%08X",unsigned(winrt::to_hresult()));
            }
        }
    }
    // Intentional keyboard/native selection, or closing the last visible
    // tab, can still activate a hidden item. Expand only as needed.
    for (auto& group : record->groups) {
        if (!group.collapsed) continue;
        if (group.members.empty() || HasMember(group, selected) || visuals.empty()) {
            group.collapsed = false;
        }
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
    if(record->persistDirty||!record->releaseSavedIds.empty()) {
        if(!record->manualId.empty()){
            FinishManualRestore(record,false,true);record->persistStatus=L"Restore stopped: groups changed";record->restoreNotice=true;
        }
        SaveLiveGroups(record,tab,SnapshotTabs(*record,tab));
    }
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
    record->queue = queue;record->uiThread=GetCurrentThreadId();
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
                try { ObserveNativeSelection(*record,target); }
                catch (...) { ClearNativeCloseEvidence(*record); }
                record->selectionToken = target.SelectionChanged([weak](auto const&, auto const&) {
                    try { if (auto state = weak.lock()) {
                        try { if (auto tab = state->tab.get()) ObserveNativeSelection(*state,tab); }
                        catch (...) { ClearNativeCloseEvidence(*state); }
                        ScheduleVisualRefresh(state);
                    }} catch (...) {}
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
                        if (ObserveNativeClose(*state)) {
                            using Change = winrt::Windows::Foundation::Collections::CollectionChange;
                            if (args.CollectionChange()==Change::ItemRemoved) state->nativeRemovalObserved=true;
                        } else ClearNativeCloseEvidence(*state);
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
                    if(tab)FinishAutoProbe(*record,tab,true);
                    RemoveCommandBarButton(*record);
                    ResetGroupDrag(*record);
                    RemoveInlineHost(*record);
                    record->chipVisuals.clear();
                    ClearChipMenus(*record);
                    ClearVisuals(*record);
                    RemoveContextMenus(*record);
                    record->closeJob.reset();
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
        // Observe the verified native command bar; actual insertion is deferred.
        if (mutation == Add && (std::wcscmp(type, L"Microsoft.UI.Xaml.Controls.CommandBar") == 0 ||
            (std::wcsstr(type, L"FileExplorerExtensions.") && std::wcsstr(type, L"CommandBar")))) {
            Inspectable command{nullptr};
            if (SUCCEEDED(diagnostics->GetIInspectableFromHandle(element.Handle,
                reinterpret_cast<::IInspectable**>(winrt::put_abi(command)))) && command) {
                auto framework = command.try_as<x::FrameworkElement>();
                if (framework)
                    ETG_LOG(L"ETG commandbar: type=%ls name=%ls thread=%lu", type,
                        framework.Name().c_str(), GetCurrentThreadId());
                if(auto bar=command.try_as<c::CommandBar>())ObserveCommandBar(bar);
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
                        while (!g_detached.load() && WaitForSingleObject(g_stop,500)==WAIT_TIMEOUT) {}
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
    Wh_Log(L"ETG Stage 6 v0.7.7: initialized in pid=%lu", GetCurrentProcessId());
    return TRUE;
}

void Wh_ModAfterInit() {
    g_stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!g_stop) {
        Wh_Log(L"ETG: event creation failed %lu", GetLastError());
        return;
    }
    g_persistWake=CreateEventW(nullptr,FALSE,FALSE,nullptr);
    if(g_persistWake) {
        g_storeWorker=CreateThread(nullptr,0,LayoutStoreWorker,nullptr,0,nullptr);
        if(!g_storeWorker)Wh_Log(L"ETG persist: store worker creation failed %lu",GetLastError());
        g_persistWorker=CreateThread(nullptr,0,PersistenceWorker,nullptr,0,nullptr);
        if(!g_persistWorker)Wh_Log(L"ETG persist: worker creation failed %lu",GetLastError());
    }
    g_worker = CreateThread(nullptr, 0, Worker, nullptr, 0, nullptr);
    if (!g_worker) {
        Wh_Log(L"ETG: worker creation failed %lu", GetLastError());
        SetEvent(g_stop); // persistence worker owns the event until uninit
    }
}

void Wh_ModUninit() {
    {
        std::lock_guard<std::mutex> lock(g_logLock);
        g_stopping.store(true);
    }
    if(g_stop)SetEvent(g_stop);
    if(g_storeWorker) {
        if(WaitForSingleObject(g_storeWorker,5000)!=WAIT_OBJECT_0) {
            Wh_Log(L"ETG persist: store cleanup timed out; restart Explorer before retesting");
            return;
        }
        CloseHandle(g_storeWorker);g_storeWorker=nullptr;
    }
    if(g_persistWorker) {
        if(WaitForSingleObject(g_persistWorker,5000)!=WAIT_OBJECT_0) {
            Wh_Log(L"ETG persist: cleanup timed out; restart Explorer before retesting");
            return;
        }
        CloseHandle(g_persistWorker);g_persistWorker=nullptr;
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
    if(g_persistWake){CloseHandle(g_persistWake);g_persistWake=nullptr;}
    if (g_stop) {
        CloseHandle(g_stop);
        g_stop = nullptr;
    }
    Wh_Log(L"ETG Stage 6 v0.7.7: stopped; subscribed=%d unadvise=0x%08X installed=%u cleared=%u",
           int(g_advised.load()), unsigned(g_cleanup.load()), g_installed.load(), g_removed.load());
}
