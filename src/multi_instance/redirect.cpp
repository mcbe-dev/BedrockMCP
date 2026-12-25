// Ported from NEL's NelAiInstance (bedrock-launch-kit, MIT License).
//
// bedrock_mcp_instance_redirect.dll: loaded into a second Minecraft instance
// before any game code runs (bedrock_mcp_instance_launch holds the main thread
// at the entry point first). Redirects SHGetKnownFolderPath for
// FOLDERID_RoamingAppData and FOLDERID_LocalAppData to
// %BEDROCK_MCP_INSTANCE_ROOT%\Roaming and \Local (falling back to %NEL_AI_ROOT%),
// so the primary "Minecraft Bedrock" folder is never opened.
// Also prevents the secondary instance from stealing foreground focus from
// another process before any in-game payload loads.
// The first 50 redirected calls are logged to <root>\redirect.log.

#include <windows.h>
#include <knownfolders.h>
#include <shlobj.h>

#include <atomic>
#include <cstring>
#include <string>

#include "MinHook.h"

namespace {

using SHGetKnownFolderPathFn = HRESULT(WINAPI*)(REFKNOWNFOLDERID, DWORD, HANDLE, PWSTR*);
SHGetKnownFolderPathFn g_original = nullptr;
std::wstring g_root;
std::atomic<int> g_logged{0};

void log_line(const std::wstring& line)
{
    if (g_logged.fetch_add(1) >= 50)
        return;
    const std::wstring file = g_root + L"\\redirect.log";
    HANDLE f = CreateFileW(file.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE)
        return;
    const std::wstring text = line + L"\r\n";
    char buf[1024];
    const int n = WideCharToMultiByte(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), buf, sizeof(buf),
                                      nullptr, nullptr);
    DWORD w = 0;
    if (n > 0)
        WriteFile(f, buf, static_cast<DWORD>(n), &w, nullptr);
    CloseHandle(f);
}

HRESULT WINAPI detour_known_folder(REFKNOWNFOLDERID id, DWORD flags, HANDLE token, PWSTR* path)
{
    const wchar_t* sub = nullptr;
    if (IsEqualGUID(id, FOLDERID_RoamingAppData))
        sub = L"\\Roaming";
    else if (IsEqualGUID(id, FOLDERID_LocalAppData))
        sub = L"\\Local";
    if (!sub || !path)
        return g_original(id, flags, token, path);
    const std::wstring target = g_root + sub;
    CreateDirectoryW(target.c_str(), nullptr);
    const std::size_t bytes = (target.size() + 1) * sizeof(wchar_t);
    auto* out = static_cast<PWSTR>(CoTaskMemAlloc(bytes));
    if (!out)
        return E_OUTOFMEMORY;
    std::memcpy(out, target.c_str(), bytes);
    *path = out;
    log_line(L"SHGetKnownFolderPath -> " + target);
    return S_OK;
}

using SetForegroundWindowFn = BOOL(WINAPI*)(HWND);
using ShowWindowFn = BOOL(WINAPI*)(HWND, int);
using SwitchToThisWindowFn = void(WINAPI*)(HWND, BOOL);
SetForegroundWindowFn g_set_fg = nullptr;
SetForegroundWindowFn g_bring = nullptr;
ShowWindowFn g_show = nullptr;
SwitchToThisWindowFn g_switch = nullptr;

bool ours(HWND h)
{
    DWORD pid = 0;
    return h && GetWindowThreadProcessId(h, &pid) && pid == GetCurrentProcessId();
}

bool other_process_in_front()
{
    return !ours(GetForegroundWindow());
}

BOOL WINAPI detour_set_fg(HWND h)
{
    return (ours(h) && other_process_in_front()) ? TRUE : g_set_fg(h);
}

BOOL WINAPI detour_bring(HWND h)
{
    return (ours(h) && other_process_in_front()) ? TRUE : g_bring(h);
}

void WINAPI detour_switch(HWND h, BOOL alt)
{
    if (!(ours(h) && other_process_in_front()))
        g_switch(h, alt);
}

BOOL WINAPI detour_show(HWND h, int cmd)
{
    if (ours(h) && other_process_in_front() && GetParent(h) == nullptr)
    {
        if (cmd == SW_SHOW || cmd == SW_SHOWNORMAL || cmd == SW_SHOWDEFAULT)
            cmd = SW_SHOWNOACTIVATE;
        else if (cmd == SW_RESTORE || cmd == SW_SHOWMAXIMIZED)
            cmd = SW_SHOWNA;
    }
    return g_show(h, cmd);
}

bool hook_user32()
{
    HMODULE u = GetModuleHandleW(L"user32.dll");
    if (!u)
        u = LoadLibraryW(L"user32.dll");
    if (!u)
        return false;
    struct Entry {
        const char* name;
        void* detour;
        void** original;
    };
    Entry hooks[] = {
        {"SetForegroundWindow", reinterpret_cast<void*>(&detour_set_fg), reinterpret_cast<void**>(&g_set_fg)},
        {"BringWindowToTop", reinterpret_cast<void*>(&detour_bring), reinterpret_cast<void**>(&g_bring)},
        {"SwitchToThisWindow", reinterpret_cast<void*>(&detour_switch), reinterpret_cast<void**>(&g_switch)},
        {"ShowWindow", reinterpret_cast<void*>(&detour_show), reinterpret_cast<void**>(&g_show)},
    };
    for (auto& h : hooks)
    {
        void* target = reinterpret_cast<void*>(GetProcAddress(u, h.name));
        if (!target || MH_CreateHook(target, h.detour, h.original) != MH_OK || MH_EnableHook(target) != MH_OK)
            return false;
    }
    return true;
}

bool read_root_env(std::wstring& out)
{
    wchar_t buf[MAX_PATH];
    for (const wchar_t* name : {L"BEDROCK_MCP_INSTANCE_ROOT", L"NEL_AI_ROOT"})
    {
        const DWORD n = GetEnvironmentVariableW(name, buf, MAX_PATH);
        if (n > 0 && n < MAX_PATH)
        {
            out.assign(buf, n);
            return true;
        }
    }
    return false;
}

// Two games must not share a data folder. The handle is never closed, so the lock lasts exactly as
// long as this process; start_ai_instance.ps1 checks the same file before it starts a game.
bool lock_root()
{
    return CreateFileW((g_root + L"\\instance.lock").c_str(), GENERIC_WRITE, 0, nullptr, OPEN_ALWAYS,
                       FILE_ATTRIBUTE_NORMAL, nullptr) != INVALID_HANDLE_VALUE;
}

bool install()
{
    if (!read_root_env(g_root) || !lock_root())
        return false;
    HMODULE shell32 = GetModuleHandleW(L"shell32.dll");
    if (!shell32)
        shell32 = LoadLibraryW(L"shell32.dll");
    void* target = shell32 ? reinterpret_cast<void*>(GetProcAddress(shell32, "SHGetKnownFolderPath")) : nullptr;
    if (!target)
        return false;
    if (MH_Initialize() != MH_OK)
        return false;
    if (MH_CreateHook(target, reinterpret_cast<void*>(&detour_known_folder), reinterpret_cast<void**>(&g_original)) !=
        MH_OK)
        return false;
    if (MH_EnableHook(target) != MH_OK)
        return false;
    if (!hook_user32())
        return false;
    log_line(L"installed (AppData redirect, no self-activation)");
    return true;
}

} // namespace

// Checked by bedrock_mcp_instance_launch via a remote thread before letting the game run.
extern "C" __declspec(dllexport) DWORD WINAPI BedrockMcpRedirectReady(LPVOID)
{
    return g_original ? 1u : 0u;
}

BOOL WINAPI DllMain(HINSTANCE self, DWORD reason, LPVOID)
{
    if (reason == DLL_PROCESS_ATTACH)
    {
        DisableThreadLibraryCalls(self);
        if (!install())
            return FALSE; // load failure causes the launcher to terminate the instance
    }
    return TRUE;
}
