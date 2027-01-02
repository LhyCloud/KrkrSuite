# KrkrLoad / KiriKiri2 引擎

本目录保存 KiriKiri2 引擎源码（`krkr2/`）、对应运行时清单（`krkr2_2.32.2.426_x86/`）和引擎使用的 libwebp 源码（`libwebp/`）。XP3 读写使用的 zlib（zlite）位于 `source/XP3Tool/zlib/`。以下说明引擎来源、移植、构建与兼容补丁；源码目录尽量保持纯源码/文本，不放编译产物或运行时二进制。
`source/KrkrSuite.sln` 包含 `KrkrEngine/KrkrEngine32.vcxproj`（Makefile 工程），构建时调用
`scripts/build_engine.ps1` 用 CMake 从源码编译 `KrkrEngine32.dll`，写入
`build/krkr2_engine/Release/`，再把 DLL、`source/tools/d3dx9_43.dll` 与引擎清单/许可文本复制到
`source/Release/engines/krkr2_2.32.2.426_x86/`。`KrkrLoad32.exe` 在进程内加载该 DLL 并调用
`KrkrEngineStartW`，不再依赖或启动 `tvpwin32.exe`。

| 目录 | 来源 | 说明 |
| --- | --- | --- |
| `KrkrLoad/krkr2/` | 官方仓库 <https://github.com/krkrz/krkr2> 的 `2.32stable` 分支（2010-10-26，提交 `50ccca98...`） | KiriKiri2 2.32.2.426 引擎源码，已移植到 VS2019 + CMake，并修改为导出 `KrkrEngineStartW` 的 `KrkrEngine32.dll`。已清理与本 DLL 构建无关的上游文档、插件、工具和旧工程文件，仅保留 CMake 构建所需源码。 |
| `KrkrLoad/krkr2_2.32.2.426_x86/` | 本仓库 | 仅包含 `engine.json`、`license.txt`、`readme.txt`、`D3DX9-NOTICE.txt` 等文本。 |

预编译运行时依赖只放在 `source/Release/engines/krkr2_2.32.2.426_x86/`（`KrkrEngine32.dll`、`d3dx9_43.dll`）；
构建所需的工具与依赖放在 `source/tools/`（NASM、`d3dx9_43.dll`、裁剪后的 wxWidgets/Boost 文件），
`source` 除 `Release` 与 `tools` 外不保留编译产物。

## KS2 源码移植与兼容补丁

- 基础版本为 KiriKiri2 2.32.2.426，取官方 `krkrz/krkr2` 仓库 `2.32stable` 分支源码。
- **VS2019 + CMake**：新增 `CMakeLists.txt`；把上游 Borland C++ Builder 工程中的源文件、资源及插件适配代码
  重组为 Win32 Release 构建（目标名 `KrkrEngine32`，DLL，静态 CRT `/MT`）。
- **wxWidgets 2.8.12 兼容层**：采用旧官方 MSVC 移植分支 `krkr_on_VC` 的 `my_vcl` 兼容层（使用
  `source/tools/krkr2-deps/wxWidgets-2.8.12` 的静态库），并适配 2.32 的菜单、窗体尺寸、可见性、菜单 HMENU
  以及 `TTVPPadForm` 窗口类名，供游戏 `windowEx` 插件查找窗口句柄。
- **TJS2 字节码兼容**：用同源上游 KiriKiriZ 1.4.0.8 的 TJS2 源码替换旧 TJS2，使游戏使用的
  `TJS2100` 字节码可加载；适配 `Scripts.eval/exec` 第 4 个上下文参数、`MenuItem.remove(void)` 容忍、
  `Name` 相关错误消息映射等。KiriKiri2 源码中使用 `SetPPValue("kirikiriz", 1)` 会错误引导游戏加载
  KiriKiriZ 专属插件，因此不声明 `kirikiriz`，保持 KiriKiri2 的插件加载路径。
- **依赖替换**：正则引擎使用 Boost 1.83 头文件 + `libs/regex/src` 源码（避免旧 BCB 预编译 Boost）；
  Oniguruma 6 使用 KiriKiriZ `external/onig` 源码；字符编码转换使用 KiriKiriZ 的 `cp932_uni.cpp` /
  `uni_cp932.cpp`（放在 `src/core/base/win32/`）。
- **MSVC 修正**：补齐 C++/C 语法与 CRT 差异、CP932 源文件转 UTF-8、NASM 汇编（`source/tools/nasm/nasm.exe`，
  2.10.09）及若干属性/窗口/菜单兼容补丁。
- **DLL 适配**：新增 `src/core/environ/win32/EngineDll.cpp`，导出
  `int __cdecl KrkrEngineStartW(gameRoot, mainXp3, tjsKind, tjsPath, tjsEntry, workDir, extraArgs, dllDirs)`；
  从 `tvpwin32.cpp` 抽出 `TVPRunEngineApplication`，由 DLL 入口设置当前目录、`PATH`（引擎目录、游戏目录、
  `dllDirs`）、命令行参数与全局环境后调用 KiriKiri2 主流程。
- **DirectX 9**：`source/tools/d3dx9_43.dll` 提取自 Microsoft DirectX End-User Runtimes (June 2010)，说明见
  `source/KrkrLoad/krkr2_2.32.2.426_x86/D3DX9-NOTICE.txt`。该 DLL 由构建脚本复制到 Release 的引擎目录。
- **媒体兼容**：TSS 音频在扩展名匹配失败后会回退尝试所有 TSS 插件，修复 `.ogg` 扩展名中封装 Opus 时
  `wuvorbis` 返回失败的问题；图像加载失败时按文件内容探测并解码 WebP，修复扩展名为 `.jpg` 的 WebP；
  本地路径会折叠重复的反斜杠，修复 `fstat` 移动存档时报“文件名、目录名或卷标语法不正确”的问题。
  WebP 解码使用 `source/KrkrLoad/libwebp/` 的精简 libwebp 源码。
- **宽字符 GDI 函数初始化**：`TVPInitWideNativeFunctions()` 原先依赖 `#pragma startup`
  （静态初始化阶段执行），以 DLL 形式加载时不会运行，导致 `procGetGlyphOutlineW`、
  `procGetTextExtentPoint32W` 等函数指针为空；文本含非 ANSI 字符时回退到 `wctomb` 路径，
  转换失败令 `TVPGetCharacter` 返回空指针，调用方在 `DrawTextSingle` 中对字形数据解引用时崩溃。
  现在由 `KrkrEngineStartW` 在进入 `TVPRunEngineApplication` 之前显式调用该初始化函数，
  `GetModuleHandleA` 失败时改用 `LoadLibraryA` 加载所在模块；`DrawTextSingle` 对取到的
  `tTVPCharacterData` 指针增加判空保护。

## 构建

需要 Visual Studio 2019（v142 工具集）、Windows 10 SDK、NASM 2.10.09、CMake（VS 自带）以及仓库根目录
`source/tools/krkr2-deps/` 下的 wxWidgets 2.8.12 静态库与 Boost 1.83 头文件/regex 源码。构建解决方案或直接运行脚本：

```powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File scripts\build.ps1 -Tests
```

脚本会：

1. 用 MSBuild 构建 `source\KrkrSuite.sln`（x64，包含 KrkrLoad32 与 KrkrEngine32 的 Win32 配置）；
2. 解决方案中的 `KrkrEngine32` Makefile 工程调用 `scripts\build_engine.ps1`，用 CMake 配置并构建
   `source\KrkrLoad\krkr2`（Win32 Release），输出
   `build/krkr2_engine/Release/KrkrEngine32.dll`；
3. 该脚本把引擎 DLL、`source\tools\d3dx9_43.dll` 和 `krkr2_2.32.2.426_x86` 的清单/许可文本复制到
   `source\Release\engines\krkr2_2.32.2.426_x86\`，并校验 `required_files`；
4. 带 `-Tests` 时运行 `build\tests\Release\core_tests.exe`。

也可以直接打开 `source\KrkrSuite.sln` 构建，或单独运行
`powershell.exe -NoProfile -ExecutionPolicy Bypass -File scripts\build_engine.ps1`（支持 `-Clean` / `-Rebuild`）。

`source\Release\engines\` 中不再保留旧 KiriKiriZ 引擎。其它引擎版本需另行取得源码/运行时并补充清单后接入。
