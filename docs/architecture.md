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

```plantuml
@startuml
skinparam componentStyle rectangle
skinparam legendBackgroundColor transparent
title MRC 模块与线程总览（PlantUML 组件图）

package "UI 线程（main）" {
  [main.cpp\nGLFW/ImGui 生命周期 · 帧循环] as MAIN
  [app.cpp\nApp / Session / LocalDirectory(UI端)] as APP
  [terminal.cpp\nTerminal（libvterm 封装）] as TERM
  [font_catalog.cpp\n字体扫描与 sfnt 校验] as FONT
}

package "后台线程" {
  [remote.cpp\nterminal_worker（jthread）] as TW
  [remote.cpp\nfiles_worker（jthread）] as FW
  [LocalDirectory worker（jthread）] as LDS
  [local_terminal.cpp\nConPTY reader/writer + 启动线程] as CPTY
  [App WSL 枚举线程] as WSL
}

database "Remote 共享状态\nmutex_ + wake_\n(events_/jobs_/input_/rows_)" as RQ

cloud "远端 sshd" as SSH
node "本地 shell\nPowerShell / WSL" as LSH
artifact "known_hosts /\nappearance.txt /\nconnection.txt" as CFG

MAIN --> APP : draw() → events()
MAIN ..> FONT : 启动时构建字体图集
APP --> TERM : feed()/key()/cell()
APP --> RQ : send()/resize()/enqueue()/poll()
RQ --> TW : input_/rows_ 唤醒
RQ --> FW : jobs_ 唤醒
TW --> SSH : PTY 通道（libssh2）
FW --> SSH : SFTP 子系统
TW ..> CFG : host key 落盘
FW ..> CFG
APP --> LDS : request()/poll()
APP --> CPTY : send()/take_output()/resize()
CPTY --> LSH : ConPTY 管道
APP ..> WSL : 触发枚举（Windows）
@enduml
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
  构造 `App` 时**不创建任何标签**：启动后显示无会话的开始页（"No connection" 提示 +
  **Recent connections** 列表，读取 `saved_connections.txt` 前 8 条，点击即新建预填标签并
  打开对话框）。用户也可通过标签栏尾部的 **+ New connection**（Windows 上还有 **+ Local**）
  显式建立会话。关闭标签调用该
  `Session::disconnect()` 后从 `tabs_` 移除；关到最后一个同样回到开始页，不再自动补建。
  新建标签会立刻打开连接对话框，若对话框被关掉而**从未发起过连接**，该标签随即被
  `App::draw` 丢弃（`Session::discard_requested_`），回到开始页——失败的 Connect 尝试除外，
  它会保留对话框供修改。
- `Session` 内嵌（非指针）`Remote remote_` 与 `Terminal terminal_`，并可选持有
  `std::unique_ptr<AsyncLocalTerminal>`。一个 `Session` 即一套完全独立的连接状态：
  主机、认证、终端屏幕、两端文件列表、传输队列、各类 prompt 队列都在此内。
- `App` 通过 `std::shared_ptr<WslCatalog>`（含 mutex/loading/result）在后台线程枚举
  WSL 发行版，避免阻塞 UI。

标签间只共享外观：`App::draw()` 末尾的 `App::synchronize_appearance()` 每帧把活动标签的
`terminal_font_`、字体路径与 UI scale 复制给其它标签，使外观在标签切换时保持一致。

```plantuml
@startuml
skinparam classAttributeIconSize 0
title 对象所有权（组合关系）

class "main (进程)" as MAIN {
  GLFWwindow* window
  ImGui context
}
class App {
  tabs_ : vector<Tab>
  active_tab_ / next_tab_id_
  wsl_catalog_ : shared_ptr<WslCatalog>
  +draw() / apply_pending_font()
}
class Tab {
  id : uint64
}
class Session {
  host_ / port_ / username_ …
  terminal_status_ / error_
  transfers_ : map<id, Transfer>
  scroll_ / selection_*
  +draw() / events() / connect() / disconnect()
}
class Terminal {
  vterm* / screen*
  history_ : deque(≤5000 行)
  output_ : string
}
class Remote {
  mutex_ / wake_
  events_ / jobs_ / input_
  terminal_thread_ : jthread
  files_thread_ : jthread
}
class AsyncLocalTerminal {
  state_ : shared_ptr<State>
}
class LocalDirectory {
  thread_ : jthread
  pending_ / result_（单槽）
}

MAIN *-"1" App
App *-"0..*" Tab
Tab *-"1" Session
Session *-"1" Terminal
Session *-"1" Remote
Session o-"0..1" AsyncLocalTerminal : 仅本地标签
Session *-"1" LocalDirectory
App o-"1" WslCatalog : shared_ptr\n( detach 线程写 )
@enduml
```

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

```plantuml
@startuml
title 一帧内的事件汇聚与输入回发（Session::events → terminal_view）
participant "对端 sshd" as SSH
participant "terminal_worker" as W
database "Remote 状态\n(mutex_+wake_)" as Q
participant "Session\n(UI 线程)" as S
participant "Terminal\n(libvterm)" as T

== worker 侧（后台线程） ==
SSH -> W : PTY 字节
W -> Q : emit(TerminalData)\n(events_ ≥256 时等待，形成背压)
Q -> W : poll() 取走数据后 notify 唤醒
== UI 侧（每帧一次） ==
S -> Q : poll() 搬空 events_
Q --> S : [Status / TerminalData / Directory / Progress …]
S -> T : feed(terminal_data)
T --> S : cell(row,col,scroll)（逐格绘制/复制）
S -> T : take_output()（按键/粘贴编码）
T --> S : ANSI 输入串
S -> Q : send(bytes) → notify
Q -> W : input_ 非空被唤醒
W -> SSH : channel_write
@enduml
```

## 5. 启动与帧循环

```plantuml
@startuml
title 启动序列与每帧流程（main.cpp）
start
partition "启动（一次性）" {
  :Windows: 设置 Per-Monitor V2 DPI 感知;
  :glfwInit → 创建 1180x780 窗口\n(core 3.2 · 最小 640x480 · swap interval 1);
  :ImGui context + load_terminal_font()\n(分层合并字体图集);
  :样式 · GLFW/OpenGL3 后端初始化;
  if (Windows?) then (yes)
    :注册 window refresh 回调 → render_frame;
  else (Wayland/macOS)
    :不注册（configure 风暴下会成倍拉长帧周期）;
  endif
  :构造 App（无标签，显示开始页）;
}
repeat
  :glfwPollEvents();
  :ImGui_ImplOpenGL3_NewFrame → ImGui_ImplGlfw_NewFrame → NewFrame;
  :app.draw()\n→ 各 Session::events() 汇聚后端事件\n→ 终端/文件/传输视图 → synchronize_appearance;
  :ImGui::Render → apply_pending_font();
  :glViewport/glClear → RenderDrawData → glfwSwapBuffers;
  if (--smoke-test 满 5 帧?) then (yes)
    break
  endif
  if (窗口最小化?) then (yes)
    :glfwWaitEventsTimeout(0.1) 降 CPU;
  endif
repeat while (glfwWindowShouldClose?) is (no)
:后端 shutdown → 销毁窗口/context → glfwTerminate;
stop
@enduml
```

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
| `appearance.txt` | 终端字体路径 + UI scale + 字号(pt) | `save_appearance_settings` |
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
| 字体扫描 | 系统+用户注册表/目录 | 系统与用户字体目录 | `/usr/share/fonts`、`/usr/local/share/fonts`、`$XDG_DATA_HOME/fonts`（或 `~/.local/share/fonts`）、`~/.fonts` |
| CI | 未纳入 workflow | 暂时移出矩阵（恢复需 Xcode≥26 切换） | ubuntu-24.04 (Xvfb 冒烟) |
