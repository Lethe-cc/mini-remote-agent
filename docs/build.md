# Mini Remote Client 构建、依赖与 CI

本文覆盖依赖解析策略、CMake 目标结构、preset、离线构建与 CI。模块设计见
[architecture.md](./architecture.md)，测试策略见 [testing.md](./testing.md)。

## 1. 顶层结构

[CMakeLists.txt](../CMakeLists.txt) 定义以下目标：

| 目标 | 类型 | 内容 |
| --- | --- | --- |
| `mrc_terminal` | STATIC | `src/terminal.cpp`，`PUBLIC` 链接 `mrc_vterm` |
| `mrc_remote` | STATIC | `src/remote.cpp`，链接 `${MRC_SSH2_TARGET}` + `Threads::Threads` |
| `mrc_vterm` | INTERFACE 或 STATIC | 系统 libvterm 或固定版本源码构建 |
| `mrc_imgui_core` | STATIC | ImGui 核心四个 .cpp（1.92 未提供安装的后端包） |
| `mrc_imgui_backends` | STATIC | `imgui_impl_glfw.cpp` + `imgui_impl_opengl3.cpp` |
| `imgui::imgui` | ALIAS | 指向 `mrc_imgui_backends` |
| `mini-remote-client` | 可执行 | `main.cpp` `app.cpp` `font_catalog.cpp` `local_terminal.cpp` |
| `app_test` / `terminal_test` / `remote_test` / `local_terminal_test` | 可执行 | 见 testing.md |

全局设置：C++20（无 GNU 扩展）、`CMAKE_EXPORT_COMPILE_COMMANDS=ON`。

**默认构建类型**：单配置生成器且调用方未指定时默认 `Release`。此前留空会让 CMake
完全不传 `-O`，未优化的 ImGui/GLFW/libvterm 目标文件直接主导每帧开销。
`CMAKE_CONFIGURATION_TYPES` 存在（多配置生成器）时该默认不生效，preset 也不受影响。

其他约定：

- `GL_SILENCE_DEPRECATION`（Apple 自 10.14 起把 OpenGL 3.2 整体标记为 deprecated，
  这是 Apple 官方指定的静默开关，非掩盖真实告警）。
- 禁用 CMake 用户/系统包注册表（`CMAKE_EXPORT_NO_PACKAGE_REGISTRY` 等）：某个
  FetchContent 子项目调用 `export(PACKAGE)` 会把其构建树注册进去，导致后续
  `find_package` 解析到另一个构建目录。

## 2. 依赖解析策略

每个依赖由 [cmake/](../cmake) 下的独立模块处理，统一遵循**"先找系统库，否则构建
固定版本 tarball"**：

| 依赖 | 系统搜索顺序 | 固定版本 | 强制源码开关 |
| --- | --- | --- | --- |
| GLFW | `find_package(glfw3 CONFIG)` | 3.5.1 | `MRC_BUNDLED_GLFW` |
| Dear ImGui | `find_package(imgui CONFIG)` | 1.92.9 | `MRC_BUNDLED_IMGUI` |
| libssh2 | `find_package(libssh2 CONFIG)` → 头文件+库 | 1.11.1 | `MRC_BUNDLED_SSH2` |
| libvterm | `find_path(vterm.h)` + `find_library` | 0.3.3（neovim commit） | `MRC_BUNDLED_VTERM` |

Homebrew 没有 `imgui` formula，因此 ImGui 及其 GLFW/OpenGL3 后端通常从源码构建。

### 2.1 PinnedSource.cmake 的三个 helper

- `mrc_dependency_url(OUT NAME n VERSION v URL u SHA256 d)`：若
  `MRC_LOCAL_DEPS_DIR`（默认 `build-deps/`）中存在 `<name>-<version>.tar.gz` **且其
  SHA-256 与固定摘要一致**，则改用 `file://` URL；不一致则告警并回落网络下载。
  升级依赖时同时更新 `MRC_<DEP>_VERSION` 与 `MRC_<DEP>_SHA256`；把摘要置空可临时关闭校验。
  注意：当前仓库并未实际附带这些 tarball，需自行放入才能离线复用。
- `mrc_dependency_hash(OUT NAME n SHA256 d)`：有摘要时输出 `URL_HASH SHA256=...`，
  空摘要则明确输出"校验已关闭"。
- `mrc_fetch_populate(name KEY=VALUE ...)`：部分被固定项目声明的
  `cmake_minimum_required` 过旧，其 `option()` 会忽略目录级变量，故这些开关必须经
  **缓存**注入。该函数记录原缓存状态、`FORCE` 写入、`FetchContent_MakeAvailable`
  之后完整还原（原本不存在的键则删除），从而不污染本项目的 `BUILD_TESTING` 等选项。

### 2.2 libssh2 的版本下限

`MRC_SSH2_MINIMUM=1.11.1`。找到系统库时从 `libssh2.h` 解析
`LIBSSH2_VERSION_MAJOR/MINOR/PATCH` 并打印检测版本；低于下限时告警——远端覆盖
（overwrite）依赖 1.11.1 引入的 `posix-rename@openssh.com` 支持，否则 MRC 选择拒绝覆盖
而不是"先删再改名"。bundled 构建用 OpenSSL 作为 crypto backend（`CRYPTO_BACKEND=OpenSSL`），
静态链接。

bundled libssh2 会打印一条来自其自身 `cmake_minimum_required(VERSION 3.7)` 的弃用提示，
属于该项目而非本仓库。

### 2.3 libvterm 的生成步骤

libvterm 需要把 `.tbl` 编码表转成 C 头：`cmake/VTerm.cmake` 找到 Perl 后对每张表运行
`tbl2inc_c.pl`，生成 `src/encoding/*.inc`，再以 `C_STANDARD 99` 构建。这就是 Perl 被列为
必需前置条件的原因。

### 2.4 MinGW 运行时搬运

`mrc_stage_mingw_runtime(target)`：仅 MINGW 生效，把 `libgcc_s_seh-1.dll`、
`libstdc++-6.dll`、`libwinpthread-1.dll`（以及 OpenSSL 动态链接时的 `libcrypto-*.dll`）
`copy_if_different` 到可执行文件目录。主程序与每个测试可执行文件都会调用它，
否则测试同样起不来。

## 3. Preset

[CMakePresets.json](../CMakePresets.json) 以隐藏 `base`（Ninja + `BUILD_TESTING=ON`）为根：

| preset | binaryDir | 构建类型 | 说明 |
| --- | --- | --- | --- |
| `system` | `build/system` | Debug | 优先用系统 GLFW/ImGui/libssh2 |
| `release` | `build/release` | Release | 同 `system` 的依赖搜索，开优化 |
| `bundled` | `build/bundled` | Release | 四个依赖全部 `MRC_BUNDLED_*=ON` |

`buildPresets` 与 `testPresets` 同名一一对应（`outputOnFailure: true`）。
日常建议用 `release` 或 `bundled` 做性能相关验证，`system` 便于断点调试。

## 4. 依赖安装速查

macOS（Homebrew，全部可选——缺失时自动回落源码）：

```sh
brew install cmake ninja glfw libssh2 libvterm
```

Linux（Debian 13 / GCC 14 已验证；`xorg-dev` 是 GLFW 构建 X11 后端所需，
`libwayland-dev` + `libxkbcommon-dev` 是 Wayland 后端所需——GLFW 默认同时构建两个
后端，Wayland 部分还需要 `wayland-scanner`，由 `libwayland-dev` 依赖的
`libwayland-bin` 提供）：

```sh
sudo apt install cmake ninja-build pkg-config libglfw3-dev libssh2-1-dev libvterm-dev libgl1-mesa-dev xorg-dev libwayland-dev libxkbcommon-dev
```

`fonts-noto-cjk` 不是构建依赖，但 `app_test` 的字体覆盖用例需要系统存在 CJK 字体
（候选路径由 `load_terminal_font_impl` 固定），精简系统上请一并安装。

Windows：Visual Studio/MinGW + C++20；ConPTY 需要 Windows 10 1809+。Windows 特有资源
在 `src/app.rc`（`assets/app.ico` 与 `assets/window-icon.rgba` 通过 `OBJECT_DEPENDS`
建立依赖，`WIN32_EXECUTABLE TRUE` 使程序不另开控制台窗口）。

MinGW 用户可在 PowerShell 中使用 [build-windows.ps1](../scripts/build-windows.ps1)：

```powershell
.\scripts\build-windows.ps1 -Test
.\build\windows-mingw\mini-remote-client.exe
```

脚本使用 `bundled` preset，配置并构建到 `build\windows-mingw`；`-Test` 额外运行 CTest。
需预先准备 CMake 3.22+、Ninja、MinGW-w64 C/C++ 编译器、Perl 和兼容的 OpenSSL
开发库。脚本优先使用 PATH 中的 MinGW，否则尝试 CodeBlocks 的默认安装位置；也可用
`-MingwBin` 指定。OpenSSL 默认使用 `OPENSSL_ROOT_DIR` 环境变量或
`build\mingw-openssl\ucrt64`，其他位置可用 `-OpenSslRoot` 指定。Perl 可从 PATH
或当前用户安装的 Git for Windows 发现。可用 `-CaFile` 指定可信 CA 证书包、
`-BuildDir` 指定其他构建目录；相对路径基于项目根目录。脚本不安装依赖，但首次配置可能
按 §2 的策略下载并构建固定版本依赖。更换工具链时应使用新的构建目录，避免复用旧缓存。

脚本默认目录与 preset 自带的目录不同：脚本使用 `build\windows-mingw`，而直接运行
`cmake --preset bundled` 使用 `build\bundled`。单独测试或启动脚本构建的程序时使用：

```powershell
ctest --test-dir build\windows-mingw --output-on-failure
.\build\windows-mingw\mini-remote-client.exe
```

#### 准备 MinGW OpenSSL 开发库

需要与 MinGW 的架构和运行时匹配的头文件、库和运行时 DLL，而不仅是 `openssl.exe`。
例如，x86-64 UCRT MinGW 可使用 [MSYS2 的 UCRT64 OpenSSL 包](https://packages.msys2.org/packages/mingw-w64-ucrt-x86_64-openssl)，
无需安装 MSYS2。本机验证使用 4.1.1-3 包；以下在项目根目录下载、校验并解压该版本，
要求 `tar.exe` 支持 zstd。若已有兼容 OpenSSL，跳过下载并直接用 `-OpenSslRoot` 指向
其包含 `include` 和 `lib` 的根目录。

```powershell
$pkg = "$PWD\build\openssl-ucrt64.pkg.tar.zst"
$dest = "$PWD\build\mingw-openssl"
if ((Test-Path $dest) -or (Test-Path $pkg)) {
    throw 'OpenSSL directory or archive already exists; reuse it or choose new paths.'
}
New-Item -ItemType Directory -Force $dest | Out-Null
curl.exe -fL "https://mirror.msys2.org/mingw/ucrt64/mingw-w64-ucrt-x86_64-openssl-4.1.1-3-any.pkg.tar.zst" -o $pkg
if ($LASTEXITCODE -ne 0) { throw 'OpenSSL download failed.' }
if ((Get-FileHash $pkg -Algorithm SHA256).Hash -ne '1359ca71bb15cabd8104a0421eaf88af72e3fbaec56c8789fcb28678908e9a12') {
    throw 'OpenSSL archive hash mismatch.'
}
tar.exe -xf $pkg -C $dest
if ($LASTEXITCODE -ne 0) { throw 'OpenSSL extraction failed.' }
.\scripts\build-windows.ps1 -OpenSslRoot "$dest\ucrt64" -Test
```

包版本更新时，应从包页面核对下载地址及 SHA-256，不能只替换版本号。上例中的
`build\mingw-openssl\ucrt64` 恰好也是脚本默认位置。

#### Windows 验证范围

2026-12-28 本机已用 MinGW-w64 GCC 14.2、CMake 3.31.5、Ninja 1.12.1 和 OpenSSL 4.1.1
执行脚本的 `bundled` 配置、构建与 `-Test`：`terminal`、`app`、`local_terminal`
三项通过。SSH/SFTP 集成测试和 GUI 冒烟未执行；Windows 目前不在 CI 矩阵中。
GUI 冒烟需在有桌面会话时手动运行：

```powershell
.\build\windows-mingw\mini-remote-client.exe --smoke-test
```

#### TLS 证书排查

若 MinGW 自带的 CMake 下载依赖时报告 `certificate signer not trusted`，可指定可信
CA 证书包，不要关闭 TLS 校验。例如在 PowerShell 中使用 Git for Windows 自带的证书包
（按实际安装位置修改并确认文件存在）。以下是**直接使用 preset** 的命令，操作的是
`build\bundled`，不是脚本的 `build\windows-mingw`：

```powershell
$caFile = Join-Path $env:LOCALAPPDATA 'Programs\Git\usr\ssl\certs\ca-bundle.crt'
Test-Path $caFile
$ca = $caFile.Replace('\', '\\')
cmake --preset bundled "-DCMAKE_TLS_CAINFO:STRING=$ca" "-DCMAKE_TLS_VERIFY=ON"
cmake --build --preset bundled
ctest --preset bundled
```

配置仍需先准备 CMake、Ninja、Perl、C++20 编译器和与工具链兼容的 OpenSSL 开发库；
若 OpenSSL 不在默认搜索路径，通过 `OPENSSL_ROOT_DIR` 指定。上述 CA 路径中的反斜杠
加倍是为了让 CMake 生成的下载脚本正确解析路径。

## 5. 离线 / 气隙构建

1. 在别处下载 tarball 放入 `build-deps/<name>-<version>.tar.gz`（摘要必须匹配，见 §2.1），
   或直接预解压并 `-DFETCHCONTENT_SOURCE_DIR_<NAME>=/path/to/source`。
2. 依赖已全部 populate 后可用 `-DFETCHCONTENT_FULLY_DISCONNECTED=ON` 跳过网络步骤。
3. 注意构建目录会记录 CMake 被调用时的**路径拼写**。若存在符号链接（例如
   `/Users/x/workspace` → `/Volumes/workspace`），重新配置后 FetchContent 仍保留原拼写，
   混用两种拼写会让 clangd 的 `-I` 路径匹配不上，表现为成串假错误
   （`std::jthread`、`std::filesystem`、`ImFont`）。请始终用同一路径调用 CMake、编辑器与
   clangd；标准库头找不到时用 `--query-driver=/usr/bin/c++` 让实际编译器提供，
   **不要**在源码里硬编码机器相关的标准库路径。
   `.clangd` 与 `.vscode/settings.json` 指向 `build/system`，改用其它目录需同步修改。

## 6. 警告策略

`cmake/Warnings.cmake` 提供 `mrc_target_warnings(<target> ...)`，对本项目自有目标加
`-Wall -Wextra -Wpedantic`。刻意**逐目标**而非目录级 `add_compile_options()`：后者会波及
随后加入的 FetchContent 子项目（仅 GLFW 在同样开关下就产生 88 条告警），把自有代码的真实
问题淹没在第三方噪声里。

## 7. CI

[.github/workflows/build.yml](../.github/workflows/build.yml)（`permissions: contents: read`，
checkout 固定到 commit SHA 且 `persist-credentials: false`）：

- 矩阵当前为 `os: [ubuntu-24.04]` × `preset: [system, bundled]`，`fail-fast: false`。
  macOS 作业已暂时移出矩阵（runner 排队慢，且镜像需要显式切换 Xcode）：workflow 保留了
  `Select Xcode` 步骤——项目使用 `std::jthread`/`std::stop_token`，macos-15 镜像默认的
  Xcode 16.x libc++ 仍把它们门控在 `_LIBCPP_HAS_NO_EXPERIMENTAL_STOP_TOKEN` 实验宏后面，
  必须切到 Xcode ≥26（LLVM 20 起特性毕业）才能编译；macos-14 镜像装不了 Xcode 26
  （要求 macOS 15.6+）。恢复 macOS 覆盖时把 `macos-15` 加回 `os` 列表即可。
- Linux 前置：`cmake ninja-build perl pkg-config libssl-dev xorg-dev libgl1-mesa-dev xvfb libwayland-dev libxkbcommon-dev fonts-noto-cjk`
  （Wayland 两包供 bundled preset 的 GLFW Wayland 后端与 `wayland-scanner`；
  `fonts-noto-cjk` 供 `app_test` 的汉字覆盖断言，runner 默认不带 CJK 字体）；
  macOS 前置：`cmake ninja perl pkg-config openssl@3`。
- 步骤：`cmake --preset` → `cmake --build --preset` → `ctest --preset` →
  GUI 冒烟。Linux 用 `xvfb-run -a ./build/<preset>/mini-remote-client --smoke-test`；
  macOS 不跑冒烟——runner 虚拟机没有 OpenGL core profile 像素格式（NSGL 建窗即失败），
  而 `--smoke-test` 需要真实窗口服务会话，同一帧循环已由 Linux 侧覆盖。

`--smoke-test` 渲染 5 帧后退出，需要可用的窗口服务；在无图形会话（如 headless SSH）中
不可运行。集成测试（`MRC_SSH_INTEGRATION_TESTS`）在 CI 中保持关闭：macOS 上非 root 无法
让 `sshd` 建立 PTY 会话。

## 8. 分发说明

当前项目**不产出签名 bundle 或安装器**，可执行文件直接位于构建目录。若需分发，请自行
附上运行时库与第三方许可证文件；MinGW 构建已把所需 GCC 运行时 DLL（及动态链接的
OpenSSL crypto DLL）暂存到可执行文件旁。
