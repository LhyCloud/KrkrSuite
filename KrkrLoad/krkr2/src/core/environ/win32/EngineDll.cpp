#include <windows.h>
#include <shellapi.h>
#include <stdlib.h>
#include <string>
#include <vector>
#include <cstdio>

extern int TVPRunEngineApplication(int argc, char **argv);
extern void TVPInitWideNativeFunctions();
extern HINSTANCE HInstance;

namespace {

bool g_running = false;

std::string WideToAnsi(const std::wstring& text)
{
	if(text.empty()) return std::string();
	const int length = ::WideCharToMultiByte(CP_ACP, 0, text.c_str(), static_cast<int>(text.size()),
		nullptr, 0, nullptr, nullptr);
	if(length <= 0) return std::string();
	std::string result(static_cast<size_t>(length), '\0');
	::WideCharToMultiByte(CP_ACP, 0, text.c_str(), static_cast<int>(text.size()),
		&result[0], length, nullptr, nullptr);
	return result;
}

std::wstring GetEnvironmentValue(const wchar_t* name)
{
	std::wstring value;
	DWORD size = 256;
	for(;;)
	{
		value.resize(size);
		const DWORD copied = ::GetEnvironmentVariableW(name, &value[0], size);
		if(copied == 0)
		{
			value.clear();
			return value;
		}
		if(copied < size)
		{
			value.resize(copied);
			return value;
		}
		size = copied + 1;
	}
}

std::wstring GetModulePath(HMODULE module)
{
	std::wstring path(MAX_PATH, L'\0');
	for(;;)
	{
		const DWORD copied = ::GetModuleFileNameW(module, &path[0], static_cast<DWORD>(path.size()));
		if(copied == 0) return std::wstring();
		if(copied < path.size())
		{
			path.resize(copied);
			return path;
		}
		path.resize(path.size() * 2);
	}
}

std::wstring GetDirectoryName(const std::wstring& path)
{
	const size_t slash = path.find_last_of(L"\\/");
	if(slash == std::wstring::npos) return std::wstring();
	return path.substr(0, slash);
}

std::wstring StripTrailingSeparators(std::wstring path)
{
	while(path.size() > 1 && (path.back() == L'\\' || path.back() == L'/')) path.pop_back();
	return path;
}

std::wstring JoinPath(const std::wstring& dir, const std::wstring& name)
{
	if(dir.empty()) return name;
	if(name.empty()) return dir;
	if(name[0] == L'\\' || name[0] == L'/') return name;
	if(dir.back() == L'\\' || dir.back() == L'/') return dir + name;
	return dir + L"\\" + name;
}

void Log(const std::wstring& text)
{
	std::wstring line = L"[KrkrEngine2] " + text + L"\n";
	::OutputDebugStringW(line.c_str());
	const int length = ::WideCharToMultiByte(CP_UTF8, 0, line.c_str(), static_cast<int>(line.size()),
		nullptr, 0, nullptr, nullptr);
	if(length > 0)
	{
		std::string utf8(static_cast<size_t>(length), '\0');
		::WideCharToMultiByte(CP_UTF8, 0, line.c_str(), static_cast<int>(line.size()),
			&utf8[0], length, nullptr, nullptr);
		::fwrite(utf8.data(), 1, utf8.size(), stderr);
		::fflush(stderr);
	}
}

void AppendPathPart(std::wstring& path, const std::wstring& item)
{
	if(item.empty()) return;
	if(!path.empty()) path.push_back(L';');
	path += item;
}

} // namespace

extern "C" __declspec(dllexport) int __cdecl KrkrEngineStartW(
	const wchar_t* gameRoot, const wchar_t* mainXp3, const wchar_t* tjsKind,
	const wchar_t* tjsPath, const wchar_t* tjsEntry, const wchar_t* workDir,
	const wchar_t* extraArgs, const wchar_t* dllDirs)
{
	(void)tjsKind;
	(void)tjsPath;
	(void)tjsEntry;

	if(!gameRoot || !*gameRoot)
	{
		Log(L"gameRoot 为空");
		return -1;
	}
	if(g_running)
	{
		Log(L"引擎已在当前进程中启动");
		return -1;
	}

	const std::wstring gameRootPath = StripTrailingSeparators(gameRoot);
	const std::wstring workingDir =
		(workDir && *workDir) ? StripTrailingSeparators(workDir) : gameRootPath;

	HMODULE engineModule = nullptr;
	if(!::GetModuleHandleExW(
		GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
		reinterpret_cast<LPCWSTR>(&KrkrEngineStartW), &engineModule) || !engineModule)
	{
		Log(L"无法确定引擎 DLL 模块");
		return -1;
	}
	const std::wstring modulePath = GetModulePath(engineModule);
	const std::wstring engineDir = GetDirectoryName(modulePath);
	if(engineDir.empty())
	{
		Log(L"无法确定引擎 DLL 所在目录");
		return -1;
	}

	std::wstring argvStorage[2] = {
		JoinPath(gameRootPath, L"tvpwin32.exe"),
		(mainXp3 && *mainXp3) ? std::wstring(mainXp3) : gameRootPath
	};
	std::vector<std::wstring> args(argvStorage, argvStorage + 2);
	if(extraArgs && *extraArgs)
	{
		const std::wstring commandLine = L"engine " + std::wstring(extraArgs);
		int argCount = 0;
		LPWSTR* parsed = ::CommandLineToArgvW(commandLine.c_str(), &argCount);
		if(!parsed)
		{
			Log(L"解析附加参数失败");
			return -1;
		}
		for(int i = 1; i < argCount; ++i) args.push_back(parsed[i]);
		::LocalFree(parsed);
	}

	const std::wstring oldPath = GetEnvironmentValue(L"PATH");
	std::wstring newPath;
	AppendPathPart(newPath, engineDir);
	AppendPathPart(newPath, gameRootPath);
	if(dllDirs && *dllDirs)
	{
		std::wstring current;
		const std::wstring all = dllDirs;
		for(size_t i = 0; i <= all.size(); ++i)
		{
			if(i == all.size() || all[i] == L';')
			{
				AppendPathPart(newPath, current);
				current.clear();
			}
			else
			{
				current.push_back(all[i]);
			}
		}
	}
	AppendPathPart(newPath, oldPath);

	std::wstring oldCwd;
	{
		const DWORD needed = ::GetCurrentDirectoryW(0, nullptr);
		if(needed > 0)
		{
			oldCwd.resize(needed);
			const DWORD copied = ::GetCurrentDirectoryW(needed, &oldCwd[0]);
			if(copied == 0 || copied >= needed) oldCwd.clear();
			else oldCwd.resize(copied);
		}
	}

	if(newPath != oldPath)
	{
		if(!::SetEnvironmentVariableW(L"PATH", newPath.c_str()))
		{
			Log(L"设置 PATH 失败");
			return -1;
		}
	}
	if(!workingDir.empty() && !::SetCurrentDirectoryW(workingDir.c_str()))
	{
		if(newPath != oldPath) ::SetEnvironmentVariableW(L"PATH", oldPath.empty() ? nullptr : oldPath.c_str());
		Log(L"切换工作目录失败：" + workingDir);
		return -1;
	}

	std::vector<std::string> argsA;
	argsA.reserve(args.size());
	for(auto& arg : args) argsA.push_back(WideToAnsi(arg));
	std::vector<char*> argvPtrs;
	argvPtrs.reserve(argsA.size() + 1);
	for(auto& arg : argsA) argvPtrs.push_back(&arg[0]);
	argvPtrs.push_back(nullptr);

	const int oldArgc = __argc;
	char** const oldArgv = __argv;
	const HINSTANCE oldHInstance = HInstance;
	__argc = static_cast<int>(argsA.size());
	__argv = argvPtrs.data();
	HInstance = engineModule;
	g_running = true;

	Log(L"启动自编译 KiriKiri2 引擎，ExePath=" + argvStorage[0]);
	// This used to be done by "#pragma startup" in the original EXE build.
	// In the DLL build the CRT never calls it, which leaves every proc*W
	// function NULL and forces the ANSI fallbacks (broken on CJK locales).
	TVPInitWideNativeFunctions();

	const int result = TVPRunEngineApplication(__argc, __argv);

	g_running = false;
	__argc = oldArgc;
	__argv = oldArgv;
	HInstance = oldHInstance;
	if(!oldCwd.empty()) ::SetCurrentDirectoryW(oldCwd.c_str());
	if(newPath != oldPath) ::SetEnvironmentVariableW(L"PATH", oldPath.empty() ? nullptr : oldPath.c_str());
	Log(L"引擎已退出，返回码 " + std::to_wstring(result));
	return result;
}

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID)
{
	if(reason == DLL_PROCESS_ATTACH)
	{
		::DisableThreadLibraryCalls(instance);
	}
	return TRUE;
}
