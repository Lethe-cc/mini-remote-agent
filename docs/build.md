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
