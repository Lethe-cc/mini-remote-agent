# Mini Remote Client 架构设计

本文描述 Mini Remote Client（下称 MRC）的模块划分、线程模型与数据流。文档以当前
代码为准；功能层面的使用方式见 [README](../README.md)，具体算法与取舍见
[implementation.md](./implementation.md)。

MRC 是一个 C++20 单可执行程序：SSH 终端 + SFTP 文件管理。UI 由 Dear ImGui 绘制，
窗口与 OpenGL 上下文由 GLFW 提供，SSH/SFTP 由 libssh2 完成，终端转义序列由 libvterm
解释。Windows 上额外支持 PowerShell/WSL 本地终端（ConPTY）。

## 1. 模块总览

```
                 ┌─────────────────────────────────────────────┐
                 │                main.cpp (UI 线程)             │
                 │  GLFW 窗口/上下文 · ImGui 上下文 · 帧循环       │
                 │  render_frame() · 样式 · DPI(Windows)         │
                 └───────────────┬─────────────────────────────┘
                                 │ app.draw() / app.apply_pending_font()
                 ┌───────────────▼─────────────────────────────┐
                 │                  app.cpp                     │
                 │  App ── 连接标签页(Tab)管理、外观同步           │
                 │   └── Session ── 每个标签一个独立会话           │
                 │        · ImGui 视图：Terminal / Files / 传输   │
                 │        · 配置持久化、事件汇聚(events())         │
                 └──┬───────────┬───────────┬──────────┬────────┘
                    │           │           │          │
        ┌───────────▼──┐  ┌─────▼─────┐  ┌──▼───────┐  │(Windows)
        │ terminal.*    │  │ remote.*  │  │local_     │  │
        │ libvterm 封装 │  │ SSH/SFTP  │  │terminal.* │  │
        │ 屏幕/回滚/输入 │  │ 工作线程   │  │ ConPTY    │  │
        └───────────────┘  └─────┬─────┘  └────┬──────┘  │
                    ┌────────────▼──┐  ┌───────▼──────┐  │
                    │  libssh2 线程  │  │  ConPTY 线程  │  │
                    │  (terminal/    │  │  (reader/    │  │
                    │   files worker)│  │   writer)    │  │
                    └───────────────┘  └──────────────┘  │
        ┌───────────────────┐   ┌──────────────────────┐  │
        │ font_catalog.*     │   │ LocalDirectory 线程   │  │
        │ 字体扫描/校验       │   │ 后台目录扫描           │  │
        └───────────────────┘   └──────────────────────┘  │
```

源码与职责（对应 [src/](../src)）：

| 文件 | 职责 | 所属线程 |
| --- | --- | --- |
| [main.cpp](../src/main.cpp) | GLFW/OpenGL 生命周期、ImGui 初始化、帧循环、样式、Windows DPI 缩放 | UI |
| [app.cpp/.hpp](../src/app.cpp) | `App`（标签集合）与 `Session`（单会话）：所有 ImGui 视图、事件汇聚、配置读写、`LocalDirectory` | UI（`LocalDirectory` 除外） |
| [terminal.cpp/.hpp](../src/terminal.cpp) | `Terminal`：libvterm 封装、屏幕状态、回滚缓冲、键盘/粘贴编码 | UI |
| [remote.cpp/.hpp](../src/remote.cpp) | `Remote`：两条独立 libssh2 连接（terminal/files）、host key 校验、SFTP 作业队列 | 各 worker |
| [local_terminal.cpp/.hpp](../src/local_terminal.cpp) | `LocalTerminal`(ConPTY) + `AsyncLocalTerminal`(非阻塞包装) + WSL 枚举 | 独立线程 |
| [font_catalog.cpp/.hpp](../src/font_catalog.cpp) | 字体发现与 TrueType/OpenType 头校验（`supported_terminal_font`） | UI |

MRC 自身不解析 ANSI：终端仿真完全委托给 libvterm，见 [implementation.md §终端](./implementation.md)。

## 2. 对象所有权

- `main` 持有 GLFW `window`、ImGui context 和唯一的 `App app`。字体在 `App` 构造前由
  `mrc::load_terminal_font()` 生成并传入，作为默认 `terminal_font_`。
- `App` 持有 `std::vector<Tab>`，每个 `Tab` 有一个自增 `id` 与 `std::unique_ptr<Session>`。
  构造 `App` 时自动 `add_session()`，因此进程始终至少有一个标签。关闭标签调用该
  `Session::disconnect()` 后从 `tabs_` 移除；若清空则再补一个。
- `Session` 内嵌（非指针）`Remote remote_` 与 `Terminal terminal_`，并可选持有
  `std::unique_ptr<AsyncLocalTerminal>`。一个 `Session` 即一套完全独立的连接状态：
  主机、认证、终端屏幕、两端文件列表、传输队列、各类 prompt 队列都在此内。
- `App` 通过 `std::shared_ptr<WslCatalog>`（含 mutex/loading/result）在后台线程枚举
  WSL 发行版，避免阻塞 UI。

标签间只共享外观：`App::synchronize_appearance()` 每帧把活动标签的 `terminal_font_`、
字体路径与 UI scale 复制给其它标签，使外观在标签切换时保持一致。

## 3. 线程模型

MRC 有意把一切阻塞 I/O 移出 UI 线程。

| 线程 | 来源 | 生命周期 | 通信 |
| --- | --- | --- | --- |
| UI 线程 | `main` | 进程 | 每帧调用 `Session::events()` 拉取事件；写 `Remote::input_/jobs_` |
| terminal worker | `Remote::terminal_thread_` (`std::jthread`) | 一次连接 | 读 `input_`、写 `events_`；条件变量 `wake_` |
| files worker | `Remote::files_thread_` (`std::jthread`) | 一次连接 | 读 `jobs_`、写 `events_`；`wake_` |
| 本地目录扫描 | `LocalDirectory::thread_` (`std::jthread`) | 每个 `Session` | 单槽 `pending_/result_`，只保留最新请求 |
| ConPTY reader/writer | `LocalTerminal`（Windows） | 一次本地会话 | `input_queue/output_queue` + `wake` |
| ConPTY 启动 | `AsyncLocalTerminal` detach 线程 | 一次本地会话 | `State`：snapshot/input/output/size |
| WSL 枚举 | `App::refresh_wsl_distributions` detach 线程 | 一次性 | `WslCatalog` |

关键约束：

- **两条 SSH 连接彼此独立**：`terminal_worker` 与 `file_worker` 各自 `Connection::open`
  一套 socket/session，各自独立校验 host key，互不影响。断开其中一个不会拖垮另一个。
- **`Remote` 用单一 `mutex_` + `wake_` 守护** `events_/jobs_/input_/rows_/columns_/
  trust_decision_`；known_hosts 校验另有 `host_mutex_`（会话内两条连接）与进程级
  `known_hosts_mutex`（跨会话）两层串行化。
- **`Terminal` 只在 UI 线程访问**。worker 产生的原始字节经 `events_` 回传后，由
  `Session::events()` 调 `terminal_.feed()`。因此 libvterm 无需加锁。
- 所有 `jthread` 通过 `std::stop_token` 协作退出；`Remote::disconnect()` 只做
  `request_stop()` + `notify_all()`，实际资源在 worker 栈展开时释放。

## 4. 事件驱动数据流

`Remote` 与 UI 之间是**单向队列**，UI 主动轮询，worker 从不回调 UI。

```
 网络对端                      worker 线程                mutex_ 下            UI 线程
   │  PTY 数据/SFTP 结果 ─────▶ emit(Event) ───────▶ events_(deque) ──▶ Session::events()
   │                                                    (TerminalData 上限256)   │
   │◀── channel_write ◀── input_(std::string) ◀──────  Remote::send  ◀── terminal_.take_output()
   │◀── request_pty_size ◀── rows_/columns_ ◀───────── Remote::resize ◀── grid 尺寸变化
   │◀── SFTP 操作 ◀────────── jobs_(deque<FileJob>) ◀── Remote::enqueue ◀─ 文件操作
```

`Event`（[remote.hpp](../src/remote.hpp)）是统一载体，`type ∈ {Status, Error, HostKey,
TerminalData, Directory, Progress, Done, Exists, Closed}`，`files` 区分归属连接。
`emit` 有两条特殊规则（见 [implementation.md §背压](./implementation.md)）：`Progress`
事件按 job id 原地覆盖，避免刷屏；`TerminalData` 在 `events_` 达 256 时等待 UI 消费，
形成背压。`poll()` 一次性搬空 `events_` 并 `notify`（唤醒被背压阻塞的 worker）。

## 5. 启动与帧循环

`main.cpp::run_application`：

1. Windows 先设 DPI 感知（Per-Monitor V2，回退 `SetProcessDPIAware`）。
2. `glfwInit` → 建 1180x780、core 3.2 窗口 → `glfwSetWindowSizeLimits(640,480,…)` →
   `glfwSwapInterval(1)`（垂直同步）。
3. 建 ImGui context，`load_terminal_font()` 构建字体图集，套用样式，初始化 GLFW/OpenGL3 后端。
4. 帧循环：`glfwPollEvents()` → `render_frame()` → `--smoke-test` 达 5 帧则退出；
   窗口最小化时改用 `glfwWaitEventsTimeout(0.1)` 降 CPU。

`render_frame` 顺序固定：`ImGui_ImplOpenGL3_NewFrame` → `ImGui_ImplGlfw_NewFrame` →
`ImGui::NewFrame` → `app.draw()`（内部先 `events()` 汇聚事件再绘制）→ `ImGui::Render`
→ `app.apply_pending_font()` → `glViewport`/`glClear` → `RenderDrawData` → `glfwSwapBuffers`。

**窗口刷新回调仅在 Windows 注册**。Wayland 上 GLFW 会把每个 configure 事件在
`glfwPollEvents()` 内部转成该回调，而回调里的 `glfwSwapBuffers` 每次阻塞等一个合成器帧；
拖拽边角时每秒数十个 configure 会把帧周期成倍拉长（实测从 60fps 跌到约 7fps）。Wayland/macOS
的主循环本就每帧重绘，回调纯属冗余。详见 [implementation.md §窗口缩放](./implementation.md)。

## 6. 依赖与构建结构

依赖解析封装在 [cmake/](../cmake) 的模块中：每个模块**优先查找系统库，找不到才用
FetchContent 构建固定版本 tarball**（SHA-256 校验）。`MRC_BUNDLED_*=ON` 强制走源码。
共享下载/校验/子项目选项注入逻辑在 `cmake/PinnedSource.cmake`。详见 [build.md](./build.md)。

| 依赖 | 固定版本 | 用途 |
| --- | --- | --- |
| GLFW | 3.5.1 | 窗口/输入/上下文 |
| Dear ImGui | 1.92.9 | 立即模式 UI（含 GLFW/OpenGL3 后端） |
| libssh2 | 1.11.1 | SSH/SFTP（overwrite 依赖 1.11.1 的 posix-rename） |
| libvterm | 0.3.3 (neovim commit) | 终端仿真 |

## 7. 配置与持久化

`config_directory()`：Windows 用 `%APPDATA%/mini-remote-client`，其它平台用
`$XDG_CONFIG_HOME/mini-remote-client`（回退 `~/.config/…`）。目录下：

| 文件 | 内容 | 写入者 |
| --- | --- | --- |
| `connection.txt` | 活动 profile：host/port/user/auth mode/key path（**不含密码**） | `Session::save_profile` |
| `saved_connections.txt` | 已保存服务器列表 | `Session::save_saved_connections` |
| `appearance.txt` | 终端字体路径 + UI scale | `save_appearance_settings` |
| `known_hosts` | OpenSSH 格式已信任主机密钥 | `Remote` worker（原子替换） |

断开连接会清空 profile 的 host/user 并清屏，但保留已保存服务器条目；密码/口令用后从内存
抹除且从不落盘。

## 8. 平台差异一览

| 能力 | Windows | macOS | Linux |
| --- | --- | --- | --- |
| SSH 终端 / SFTP | ✓ | ✓ | ✓ |
| 本地 PowerShell/WSL | ✓ (ConPTY) | ✗ | ✗ |
| DPI 感知缩放 | ✓ (per-monitor) | 系统缩放 | 合成器缩放 |
| 刷新回调重绘 | ✓ | 主循环 | 主循环（避免 configure 风暴） |
| 字体扫描 | 系统+用户注册表/目录 | 固定候选 | 固定候选 |
| CI | 未纳入 workflow | macos-14/15 | ubuntu-24.04 (Xvfb 冒烟) |
