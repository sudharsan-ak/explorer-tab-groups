// ==WindhawkMod==
// @id              explorer-tab-groups
// @name            Explorer Tab Groups
// @description     Stage 1A: read-only Explorer and WinUI runtime discovery
// @version         0.1.0
// @author          sudharsan-ak
// @github          https://github.com/sudharsan-ak/explorer-tab-groups
// @include         explorer.exe
// ==/WindhawkMod==

// ==WindhawkModReadme==
/*
# Explorer Tab Groups - Stage 1A

Read-only diagnostic build. Enable logging in Windhawk, open File Explorer,
and look for "ETG discovery" messages. This build does not add a Groups button
or change any tabs, settings, Explorer hooks, or saved sessions.
*/
// ==/WindhawkModReadme==

#include <windhawk_api.h>
#include <windows.h>
#include <cwchar>

namespace {
HANDLE g_stop = nullptr;
HANDLE g_worker = nullptr;

BOOL CALLBACK CountExplorerWindow(HWND hwnd, LPARAM param) {
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid != GetCurrentProcessId()) return TRUE;

    wchar_t name[64]{};
    if (GetClassNameW(hwnd, name, ARRAYSIZE(name)) &&
        std::wcscmp(name, L"CabinetWClass") == 0) {
        ++*reinterpret_cast<unsigned*>(param);
    }
    return TRUE;
}

struct ModuleState {
    bool loaded = false;
    bool diagnosticsExport = false;
};

// Inspect only modules already loaded by Explorer. Do not load the runtime
// or invoke XAML diagnostics in this preflight.
ModuleState ProbeModule(PCWSTR name) {
    HMODULE module = nullptr;
    if (!GetModuleHandleExW(0, name, &module)) return {};

    ModuleState result{true,
        GetProcAddress(module, "InitializeXamlDiagnosticsEx") != nullptr};
    FreeLibrary(module);
    return result;
}

DWORD WINAPI Worker(void*) {
    unsigned previousCount = 0;
    unsigned previousFlags = 0;
    bool first = true;

    while (WaitForSingleObject(g_stop, 0) == WAIT_TIMEOUT) {
        unsigned windows = 0;
        if (EnumWindows(CountExplorerWindow,
                        reinterpret_cast<LPARAM>(&windows))) {
            auto xaml = ProbeModule(L"Microsoft.UI.Xaml.dll");
            auto udk = ProbeModule(L"Microsoft.Internal.FrameworkUdk.dll");
            auto legacy = ProbeModule(L"FrameworkUdk.dll");

            const unsigned flags =
                (xaml.loaded ? 1u : 0u) |
                (udk.loaded ? 2u : 0u) |
                (udk.diagnosticsExport ? 4u : 0u) |
                (legacy.loaded ? 8u : 0u) |
                (legacy.diagnosticsExport ? 16u : 0u);

            if (first || windows != previousCount || flags != previousFlags) {
                Wh_Log(L"ETG discovery: pid=%lu windows=%u WinUI3=%d "
                       L"Microsoft.Internal.FrameworkUdk=%d diagnosticsExport=%d "
                       L"FrameworkUdk=%d legacyExport=%d",
                       GetCurrentProcessId(), windows, int(xaml.loaded),
                       int(udk.loaded), int(udk.diagnosticsExport),
                       int(legacy.loaded), int(legacy.diagnosticsExport));
                if (windows && xaml.loaded &&
                    (udk.diagnosticsExport || legacy.diagnosticsExport)) {
                    Wh_Log(L"ETG discovery: READY (runtime/export present; "
                           L"XAML attachment not attempted)");
                }
                first = false;
                previousCount = windows;
                previousFlags = flags;
            }
        }

        if (WaitForSingleObject(g_stop, 500) != WAIT_TIMEOUT) break;
    }
    return 0;
}
}

BOOL Wh_ModInit() {
    Wh_Log(L"ETG Stage 1A: initialized in pid=%lu", GetCurrentProcessId());
    return TRUE;
}

void Wh_ModAfterInit() {
    g_stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!g_stop) {
        Wh_Log(L"ETG: CreateEventW failed: %lu", GetLastError());
        return;
    }
    g_worker = CreateThread(nullptr, 0, Worker, nullptr, 0, nullptr);
    if (!g_worker) {
        Wh_Log(L"ETG: CreateThread failed: %lu", GetLastError());
        CloseHandle(g_stop);
        g_stop = nullptr;
    }
}

void Wh_ModUninit() {
    if (g_worker) {
        SetEvent(g_stop);
        // Worker performs local inspection only, with no cross-thread COM/UI calls.
        WaitForSingleObject(g_worker, INFINITE);
        CloseHandle(g_worker);
        g_worker = nullptr;
    }
    if (g_stop) {
        CloseHandle(g_stop);
        g_stop = nullptr;
    }
    Wh_Log(L"ETG Stage 1A: stopped");
}
