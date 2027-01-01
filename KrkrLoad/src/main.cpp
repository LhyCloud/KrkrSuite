// KrkrLoad.exe 入口：最小启动器（无 COM、无 D2D/WIC 依赖）。
#include "../Common/core/pathutil.h"
#include "../Common/loader/loader.h"

#include <shellapi.h>
#include <windows.h>

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int) {
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    std::wstring rest;
    for (int i = 1; i < argc; ++i) {
        if (!rest.empty()) rest += L" ";
        rest += krkr::QuoteArgument(argv[i]);
    }
    if (argv) LocalFree(argv);
    return krkr::LoaderMain(instance, rest);
}
