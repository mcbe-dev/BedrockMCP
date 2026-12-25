// Ported from NEL's NelAiInstance (bedrock-launch-kit, MIT License).
//
// bedrock_mcp_instance_launch.exe: starts a second Minecraft instance whose
// per-user data lives in its own isolated folder. Run it inside the game's
// package identity, e.g.:
//   Invoke-CommandInDesktopPackage -PackageFamilyName Microsoft.MinecraftUWP_8wekyb3d8bbwe -AppId Game `
//       -Command <path>\bedrock_mcp_instance_launch.exe `
//       -Args '--root "C:\bedrock-mcp-ai\instance1" --dll "<path>\bedrock_mcp_instance_redirect.dll" --port 18083'
// --port is passed on as BEDROCK_MCP_PORT, the port of the MCP payload in this instance.
//
// Steps (no game code runs before step 5 confirms the redirect hook):
//   1. CreateProcess(Minecraft.Windows.exe) suspended, with APPDATA / LOCALAPPDATA /
//      BEDROCK_MCP_INSTANCE_ROOT (and legacy NEL_AI_ROOT) pointing at --root.
//   2. Patch the main thread's entry point (RCX of its initial context) with "jmp $" (EB FE);
//      resume and poll until it spins there (loader done, game entry not executed).
//   3. LoadLibraryW(bedrock_mcp_instance_redirect.dll) via a remote thread; DllMain fails
//      unless the SHGetKnownFolderPath + user32 foreground-guard hooks install cleanly.
//      It also holds <root>\instance.lock, so a second game on the same root fails here.
//   4. Call the exported BedrockMcpRedirectReady function and require return value 1.
//   5. Restore the original entry bytes and resume the game. Any failure terminates the process.
// Result lines go to stdout and <root>\launch.log.

#include <windows.h>
#include <appmodel.h>
#include <tlhelp32.h>

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace {

std::wstring g_root;

void say(const std::wstring& s)
{
    std::fwprintf(stdout, L"%ls\n", s.c_str());
    std::fflush(stdout);
    if (g_root.empty())
        return;
    HANDLE f = CreateFileW((g_root + L"\\launch.log").c_str(), FILE_APPEND_DATA, FILE_SHARE_READ, nullptr,
                           OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE)
        return;
    const std::wstring line = s + L"\r\n";
    char buf[2048];
    const int n = WideCharToMultiByte(CP_UTF8, 0, line.c_str(), static_cast<int>(line.size()), buf, sizeof(buf),
                                      nullptr, nullptr);
    DWORD w = 0;
    if (n > 0)
        WriteFile(f, buf, static_cast<DWORD>(n), &w, nullptr);
    CloseHandle(f);
}

std::wstring arg_value(int argc, wchar_t** argv, const wchar_t* name, const std::wstring& def = {})
{
    for (int i = 1; i + 1 < argc; ++i)
        if (_wcsicmp(argv[i], name) == 0)
            return argv[i + 1];
    return def;
}

std::vector<wchar_t> build_environment(const std::wstring& root, const std::wstring& port)
{
    std::vector<std::wstring> vars;
    wchar_t* block = GetEnvironmentStringsW();
    for (const wchar_t* p = block; *p; p += wcslen(p) + 1)
    {
        const std::wstring v = p;
        if (_wcsnicmp(v.c_str(), L"APPDATA=", 8) == 0 || _wcsnicmp(v.c_str(), L"LOCALAPPDATA=", 13) == 0 ||
            _wcsnicmp(v.c_str(), L"BEDROCK_MCP_INSTANCE_ROOT=", 26) == 0 ||
            _wcsnicmp(v.c_str(), L"BEDROCK_MCP_PORT=", 17) == 0 || _wcsnicmp(v.c_str(), L"NEL_AI_ROOT=", 12) == 0)
            continue;
        vars.push_back(v);
    }
    FreeEnvironmentStringsW(block);
    vars.push_back(L"APPDATA=" + root + L"\\Roaming");
    vars.push_back(L"LOCALAPPDATA=" + root + L"\\Local");
    vars.push_back(L"BEDROCK_MCP_INSTANCE_ROOT=" + root);
    vars.push_back(L"BEDROCK_MCP_PORT=" + port);
    vars.push_back(L"NEL_AI_ROOT=" + root);
    std::vector<wchar_t> out;
    for (const auto& v : vars)
    {
        out.insert(out.end(), v.begin(), v.end());
        out.push_back(0);
    }
    out.push_back(0);
    return out;
}

bool remote_call(HANDLE process, void* fn, void* arg, DWORD& code, DWORD timeout_ms)
{
    HANDLE t = CreateRemoteThread(process, nullptr, 0, reinterpret_cast<LPTHREAD_START_ROUTINE>(fn), arg, 0, nullptr);
    if (!t)
        return false;
    const bool done = WaitForSingleObject(t, timeout_ms) == WAIT_OBJECT_0;
    if (done)
        GetExitCodeThread(t, &code);
    CloseHandle(t);
    return done;
}

std::uintptr_t remote_module(DWORD pid, const std::wstring& name)
{
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, pid);
    if (snap == INVALID_HANDLE_VALUE)
        return 0;
    MODULEENTRY32W me{sizeof(me)};
    std::uintptr_t base = 0;
    for (BOOL ok = Module32FirstW(snap, &me); ok; ok = Module32NextW(snap, &me))
        if (_wcsicmp(me.szModule, name.c_str()) == 0)
            base = reinterpret_cast<std::uintptr_t>(me.modBaseAddr);
    CloseHandle(snap);
    return base;
}

int fail(PROCESS_INFORMATION& pi, const std::wstring& why)
{
    if (pi.hProcess)
        TerminateProcess(pi.hProcess, 1);
    say(L"FAILED: " + why + (pi.hProcess ? L" (instance terminated before any game code ran)" : L""));
    return 1;
}

} // namespace

int wmain(int argc, wchar_t** argv)
{
    g_root = arg_value(argc, argv, L"--root");
    const std::wstring dll = arg_value(argc, argv, L"--dll");
    const std::wstring port = arg_value(argc, argv, L"--port", L"18083");
    std::wstring exe = arg_value(argc, argv, L"--exe");
    PROCESS_INFORMATION pi{};
    if (g_root.empty() || dll.empty())
    {
        say(L"usage: bedrock_mcp_instance_launch --root <folder> --dll <bedrock_mcp_instance_redirect.dll> [--port "
            L"<1-65535>] [--exe <Minecraft.Windows.exe>]");
        return 2;
    }
    CreateDirectoryW(g_root.c_str(), nullptr);
    CreateDirectoryW((g_root + L"\\Roaming").c_str(), nullptr);
    CreateDirectoryW((g_root + L"\\Local").c_str(), nullptr);

    UINT32 len = 0;
    if (GetCurrentPackageFamilyName(&len, nullptr) == APPMODEL_ERROR_NO_PACKAGE)
        return fail(pi, L"not running inside the game's package (start it with Invoke-CommandInDesktopPackage)");
    if (exe.empty())
    {
        wchar_t path[MAX_PATH];
        UINT32 n = MAX_PATH;
        if (GetCurrentPackagePath(&n, path) != ERROR_SUCCESS)
            return fail(pi, L"GetCurrentPackagePath failed");
        exe = std::wstring(path) + L"\\Minecraft.Windows.exe";
    }
    const std::wstring dir = exe.substr(0, exe.find_last_of(L'\\'));
    std::wstring cmd = L"\"" + exe + L"\" minecraft:///";
    auto env = build_environment(g_root, port);
    STARTUPINFOW si{sizeof(si)};
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_SHOWNOACTIVATE; // do not steal foreground from the primary window
    if (!CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE,
                        CREATE_SUSPENDED | CREATE_UNICODE_ENVIRONMENT, env.data(), dir.c_str(), &si, &pi))
        return fail(pi, L"CreateProcess failed, error " + std::to_wstring(GetLastError()));
    say(L"created suspended pid " + std::to_wstring(pi.dwProcessId));

    // 2. Hold the main thread at the entry point.
    CONTEXT ctx{};
    ctx.ContextFlags = CONTEXT_FULL;
    if (!GetThreadContext(pi.hThread, &ctx))
        return fail(pi, L"GetThreadContext failed");
    const std::uintptr_t entry = ctx.Rcx;
    std::uint8_t saved[2]{};
    const std::uint8_t spin[2]{0xEB, 0xFE};
    SIZE_T io = 0;
    DWORD old_prot = 0;
    if (!ReadProcessMemory(pi.hProcess, reinterpret_cast<void*>(entry), saved, 2, &io) ||
        !VirtualProtectEx(pi.hProcess, reinterpret_cast<void*>(entry), 2, PAGE_EXECUTE_READWRITE, &old_prot) ||
        !WriteProcessMemory(pi.hProcess, reinterpret_cast<void*>(entry), spin, 2, &io))
        return fail(pi, L"could not patch the entry point");
    FlushInstructionCache(pi.hProcess, reinterpret_cast<void*>(entry), 2);
    ResumeThread(pi.hThread);
    bool at_entry = false;
    for (int i = 0; i < 600 && !at_entry; ++i)
    {
        Sleep(50);
        SuspendThread(pi.hThread);
        CONTEXT c{};
        c.ContextFlags = CONTEXT_CONTROL;
        at_entry = GetThreadContext(pi.hThread, &c) && c.Rip == entry;
        if (!at_entry)
            ResumeThread(pi.hThread);
    }
    if (!at_entry)
        return fail(pi, L"the main thread never reached the entry point");
    say(L"main thread held at the entry point");

    // 3. Load the redirect DLL.
    const std::size_t bytes = (dll.size() + 1) * sizeof(wchar_t);
    void* remote = VirtualAllocEx(pi.hProcess, nullptr, bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!remote || !WriteProcessMemory(pi.hProcess, remote, dll.c_str(), bytes, &io))
        return fail(pi, L"could not write the DLL path");
    DWORD code = 0;
    auto* load_library = reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "LoadLibraryW"));
    if (!remote_call(pi.hProcess, load_library, remote, code, 20000) || code == 0)
        return fail(pi, L"LoadLibraryW(redirect DLL) failed in the instance; another game may be using this root");

    // 4. Confirm the redirect hook is installed.
    const std::wstring name = dll.substr(dll.find_last_of(L'\\') + 1);
    const std::uintptr_t remote_base = remote_module(pi.dwProcessId, name);
    HMODULE local = LoadLibraryExW(dll.c_str(), nullptr, DONT_RESOLVE_DLL_REFERENCES);
    auto* ready_local = local ? reinterpret_cast<std::uint8_t*>(GetProcAddress(local, "BedrockMcpRedirectReady"))
                              : nullptr;
    if (!remote_base || !ready_local)
        return fail(pi, L"BedrockMcpRedirectReady not found");
    void* ready_remote = reinterpret_cast<void*>(remote_base + (ready_local - reinterpret_cast<std::uint8_t*>(local)));
    code = 0;
    if (!remote_call(pi.hProcess, ready_remote, nullptr, code, 5000) || code != 1)
        return fail(pi, L"the redirect hook is not installed");
    say(L"redirect hook installed (Roaming/Local AppData -> " + g_root + L")");

    // 5. Restore entry point and let the game run.
    if (!WriteProcessMemory(pi.hProcess, reinterpret_cast<void*>(entry), saved, 2, &io))
        return fail(pi, L"could not restore the entry point");
    VirtualProtectEx(pi.hProcess, reinterpret_cast<void*>(entry), 2, old_prot, &old_prot);
    FlushInstructionCache(pi.hProcess, reinterpret_cast<void*>(entry), 2);
    ResumeThread(pi.hThread);
    say(L"READY pid " + std::to_wstring(pi.dwProcessId));
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return 0;
}
