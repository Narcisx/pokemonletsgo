#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#include <windows.h>
#include <wchar.h>

static int file_exists_w(const wchar_t *path) {
    DWORD attr = GetFileAttributesW(path);
    return (attr != INVALID_FILE_ATTRIBUTES) && !(attr & FILE_ATTRIBUTE_DIRECTORY);
}

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE hPrev, LPWSTR lpCmdLine, int nCmdShow) {
    (void)hInst; (void)hPrev; (void)lpCmdLine; (void)nCmdShow;

    wchar_t exe_dir[MAX_PATH];
    DWORD len = GetModuleFileNameW(NULL, exe_dir, MAX_PATH);
    if (len == 0 || len >= MAX_PATH) {
        MessageBoxW(NULL, L"No se pudo determinar la ruta de KantoLink.", L"KantoLink", MB_ICONERROR);
        return 1;
    }
    wchar_t *last_slash = wcsrchr(exe_dir, L'\\');
    if (last_slash) *last_slash = L'\0';

    wchar_t py_path[MAX_PATH];
    wchar_t app_path[MAX_PATH];
    swprintf(py_path, MAX_PATH, L"%ls\\.venv\\Scripts\\pythonw.exe", exe_dir);
    swprintf(app_path, MAX_PATH, L"%ls\\launcher\\app.py", exe_dir);

    if (!file_exists_w(app_path)) {
        MessageBoxW(NULL, L"No se encontro launcher\\app.py en la carpeta del juego.", L"KantoLink", MB_ICONERROR);
        return 1;
    }

    wchar_t cmdline[MAX_PATH * 3];
    if (file_exists_w(py_path)) {
        swprintf(cmdline, MAX_PATH * 3, L"\"%ls\" \"%ls\"", py_path, app_path);
    } else {
        swprintf(cmdline, MAX_PATH * 3, L"pythonw.exe \"%ls\"", app_path);
    }

    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    ZeroMemory(&si, sizeof(si));
    ZeroMemory(&pi, sizeof(pi));
    si.cb = sizeof(si);

    BOOL ok = CreateProcessW(
        NULL,
        cmdline,
        NULL,
        NULL,
        FALSE,
        CREATE_NO_WINDOW,
        NULL,
        exe_dir,
        &si,
        &pi
    );

    if (!ok) {
        MessageBoxW(
            NULL,
            L"No se pudo iniciar KantoLink.\nAsegurate de que exista .venv\\Scripts\\pythonw.exe.",
            L"KantoLink",
            MB_ICONERROR
        );
        return 1;
    }

    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    return 0;
}
