/* Start the English game from a normal double click: run.py's settings, but with sound, normal priority and a visible window.
 * Paths are relative to this program's folder:
 *   game.ini     [paths] root=<folder with disc_en, work and ext>   [video] fullscreen=0/1
 *   data\        saves, install, caches     log.txt  the last run
 * --test-desktop NAME / --mute / --exit-after S are for hidden, silent tests. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>

static WCHAR here[MAX_PATH], root[MAX_PATH], tmp[4 * MAX_PATH];

static int fail(const WCHAR* text)
{
    MessageBoxW(NULL, text, L"Super Robot Wars OG 2nd", MB_OK | MB_ICONERROR);
    return 1;
}

static void set_path(const WCHAR* name, const WCHAR* base, const WCHAR* rel)
{
    swprintf(tmp, _countof(tmp), L"%ls\\%ls", base, rel);
    SetEnvironmentVariableW(name, tmp);
}

static void make_dir(const WCHAR* rel)
{
    swprintf(tmp, _countof(tmp), L"%ls\\%ls", here, rel);
    CreateDirectoryW(tmp, NULL);
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE prev, PWSTR cmd, int show)
{
    (void)inst; (void)prev; (void)cmd; (void)show;
    WCHAR ini[MAX_PATH], exe[MAX_PATH], elf[MAX_PATH], line[3 * MAX_PATH], log[MAX_PATH], run[MAX_PATH], full[8];
    WCHAR* desk = NULL;
    int mute = 0, argc = 0;
    DWORD limit = INFINITE;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    for (int i = 1; argv && i < argc; i++) {
        if (!wcscmp(argv[i], L"--mute")) mute = 1;
        else if (!wcscmp(argv[i], L"--test-desktop") && i + 1 < argc) desk = argv[++i];
        else if (!wcscmp(argv[i], L"--exit-after") && i + 1 < argc) limit = (DWORD)_wtoi(argv[++i]) * 1000;
    }

    GetModuleFileNameW(NULL, here, MAX_PATH);
    WCHAR* cut = wcsrchr(here, L'\\');
    if (cut) *cut = 0;
    swprintf(ini, MAX_PATH, L"%ls\\game.ini", here);
    GetPrivateProfileStringW(L"paths", L"root", L"", root, MAX_PATH, ini);
    GetPrivateProfileStringW(L"video", L"fullscreen", L"0", full, 8, ini);
    swprintf(exe, MAX_PATH, L"%ls\\srwog2.exe", here);
    swprintf(elf, MAX_PATH, L"%ls\\work\\en\\EBOOT_en.elf", root);
    if (GetFileAttributesW(exe) == INVALID_FILE_ATTRIBUTES) return fail(L"srwog2.exe is missing from this folder.");
    if (!root[0] || GetFileAttributesW(elf) == INVALID_FILE_ATTRIBUTES)
        return fail(L"The game files were not found. In game.ini, root= must name the folder that holds disc_en, work and ext.");

    /* One copy at a time: two would write the same save folder. */
    CreateMutexW(NULL, FALSE, L"Local\\srwog2-windows");
    if (GetLastError() == ERROR_ALREADY_EXISTS) return fail(L"The game is already running.");

    make_dir(L"data"); make_dir(L"data\\dev_hdd0"); make_dir(L"data\\dev_hdd0\\game");
    make_dir(L"data\\dev_hdd0\\home"); make_dir(L"data\\dev_hdd0\\home\\00000001");
    make_dir(L"data\\dev_hdd0\\home\\00000001\\savedata");
    make_dir(L"data\\dev_hdd1"); make_dir(L"data\\cache");

    set_path(L"PS3_VFS_ROOT", root, L"disc_en");
    set_path(L"PS3_GAMEDATA_ROOT", here, L"data");
    set_path(L"PS3_HDD0_ROOT", here, L"data\\dev_hdd0");
    set_path(L"PS3_HDD1_ROOT", here, L"data\\dev_hdd1");
    set_path(L"PS3_EDAT_CACHE", here, L"data\\cache");
    set_path(L"PS3RECOMP_FFMPEG_AVCODEC", root, L"ext\\rpcs3\\avcodec-63.dll");
    set_path(L"PS3RECOMP_FFMPEG_AVUTIL", root, L"ext\\rpcs3\\avutil-61.dll");
    set_path(L"PS3_DEV_FLASH", root, L"ext\\rpcs3\\portable\\dev_flash");
    SetEnvironmentVariableW(L"PS3_TITLE", L"Super Robot Wars OG 2nd");
    SetEnvironmentVariableW(L"PS3_VERBOSE", L"0");
    SetEnvironmentVariableW(L"PS3_ENTER_BUTTON", L"circle");
    SetEnvironmentVariableW(L"GCM_FIFO_SEGMENT", L"0x8000");
    SetEnvironmentVariableW(L"SPU_INTERP_UNLIFTED", L"1");
    SetEnvironmentVariableW(L"PS3RECOMP_FULLSCREEN", full);
    SetEnvironmentVariableW(L"PS3_MUTE", mute ? L"1" : NULL);

    SECURITY_ATTRIBUTES sa = { sizeof sa, NULL, TRUE };
    swprintf(log, MAX_PATH, L"%ls\\log.txt", here);
    HANDLE out = CreateFileW(log, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    HANDLE nul = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, NULL);
    STARTUPINFOW si = { sizeof si };
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = nul; si.hStdOutput = out; si.hStdError = out;
    si.lpDesktop = desk;
    PROCESS_INFORMATION pi;
    swprintf(line, _countof(line), L"\"%ls\" \"%ls\"", exe, elf);
    swprintf(run, MAX_PATH, L"%ls\\data", here);
    if (!CreateProcessW(exe, line, NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL, run, &si, &pi)) return fail(L"The game could not be started.");
    if (WaitForSingleObject(pi.hProcess, limit) == WAIT_TIMEOUT) { TerminateProcess(pi.hProcess, 0); return 0; }
    DWORD code = 0;
    GetExitCodeProcess(pi.hProcess, &code);
    if (code && !desk) {
        swprintf(tmp, _countof(tmp), L"The game stopped unexpectedly (code %08lX). Details are in log.txt in this folder.%ls", code,
                 code == 3 ? L"\n\nThis processor does not support AVX2, which the game needs." : L"");
        return fail(tmp);
    }
    return (int)code;
}
