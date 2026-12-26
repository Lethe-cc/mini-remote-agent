# Mini Remote Client 测试文档

本文记录各测试目标覆盖什么、如何运行、以及为什么这样组织。构建方式见
[build.md](./build.md)。

## 1. 测试矩阵总览

| 可执行文件 | 目标层 | 需要网络/服务 | 平台 | CI 中运行 |
| --- | --- | --- | --- | --- |
| `terminal_test` | libvterm 封装 | 否 | 全平台 | ✓ |
| `app_test` | UI 逻辑 + 配置 + 字体 | 默认否（可选 live） | 全平台 | ✓（默认用例） |
| `remote_test` | SSH/SFTP 客户端 | 需要 sshd | Linux/macOS/Windows | 仅手动（`MRC_SSH_INTEGRATION_TESTS`） |
| `local_terminal_test` | ConPTY | 需要 PowerShell/WSL | 仅 Windows | 仅 Windows 工作流（当前未启用） |
| `--smoke-test` | 真实 GLFW/OpenGL 帧循环 | 否 | 全平台 | ✓（Linux 走 Xvfb） |

运行方式统一走 CTest preset：

```sh
cmake --preset system
cmake --build --preset system
ctest --preset system           # 默认 = terminal + app
```

## 2. terminal_test（终端原语）

无 ImGui、无网络，直接驱动 `mrc::Terminal`。断言式（`require` 失败即 `exit(1)`）：

- 文本渲染与 ANSI 颜色（`\x1b[31m` 使红分量 > 绿分量）。
- alt-screen 进出后主屏内容复原（`\x1b[?1049h` / `l`）。
- UTF-8 解码与宽字符：`中` 落在指定行列且 `width == 2`。
- 按键编码：上箭头 → `\x1b[A`；Ctrl+C → `\x03`。
- bracketed paste：`\x1b[?2004h` 后 `paste("text")` → `\x1b[200~text\x1b[201~`。
- 回滚：多行滚动后 `history_size() > 0`，且 `visible_text(scroll)` 能读到历史。
- `resize(10,40)` 生效；`reset()` 清空回滚（这也是"断连清屏"的原语保证）。

## 3. app_test（UI 层，无需 GUI 服务）

复用 `src/app.cpp` + `src/font_catalog.cpp` + `src/local_terminal.cpp` 真实编译，但**不建
窗口**：手工 `ImGui::CreateContext()`、设定 `io.DisplaySize = 1180x780`、`AddFontDefault()`
后直接调用 `App::draw()` 组帧。这样 ImGui 布局/交互逻辑可在无显示环境（CI）验证。

关键夹具：`ConfigFixture` 把 `XDG_CONFIG_HOME`（Windows 为 `APPDATA`）指向临时目录并在结束
恢复/清理，保证测试绝不写用户真实配置。`close_open_popups()` 先检查
`OpenPopupStack.empty()` 再 `ClosePopupToLevel`——后者对空栈会 assert，而启动已不再自动开
对话框，故必须防护。

覆盖用例：

| 用例 | 断言内容 |
| --- | --- |
| `test_local_directory` | 后台扫描、排序、非法路径、**被取代请求**（最新请求胜出） |
| `test_appearance_settings_round_trip` | `appearance.txt` 存读一致性与 scale 夹紧 |
| `test_windows_font_catalog`（仅 Windows） | 字体扫描去重、扩展名过滤、非法文件拒绝 |
| `test_posix_font_catalog`（仅 Linux/macOS） | 系统目录扫描出 ≥2 个字体；用户目录（`$XDG_DATA_HOME/fonts`、`~/.fonts`、`~/Library/Fonts`）与嵌套子目录命中 fixture；`.fon`/伪 ttf 被拒；路径去重 |
| `test_app_applies_saved_ui_scale` | 从配置恢复 scale 并作用于 style |
| `test_connection_dialog_layout` | 对话框可缩放、DPI/尺寸变化后不重置用户拖动尺寸、标题栏拖动 |
| `test_terminal_context_menu` | 右键菜单 Copy/Paste 项与粘贴需连接态 |
| `test_start_page_recent_connections` | 开始页 Recent 列表点击 → 新建标签、预填身份、打开对话框；关对话框未连接 → 标签丢弃 |
| `test_multiple_connection_tabs` | 启动无标签的开始页、**从未连接的标签随对话框关闭被丢弃**、多标签独立、关闭标签回到开始页（不自动补建）、先连接后断开的标签保留 |
| `test_identity_cleared_on_disconnect` | 见下 |
| `test_terminal_font_covers_cjk` | 真实字体含 `中` `国` 及制表符/希腊字符 |
| `test_terminal_font_ranges_cover_prompt_icons` | ranges 含私用区与符号块 |
| `test_icon_font_merge` | 装有 Nerd/Powerline 时合并不丢主 face |

**断连身份遗忘**（`test_identity_cleared_on_disconnect`）：连接一个无人监听的端口，等两个
worker 都报 Closed，断言 host/username 输入为空、屏幕上无可打印内容、无遗留 popup，且**重新
构造一个读取同一 profile 的 `App` 后仍无 host/username**——即落盘也被清掉，而非只清内存。

**ImGui 事件注入**：主流程直接用 `io.AddMousePosEvent` / `AddMouseButtonEvent` 点击 Files
标签，验证 `SelectedTabId` 切换成功；随后把 `io.DisplaySize` 压到 640x480 再组帧，确认
`TotalVtxCount > 0`（小窗口不会白屏）。

**可选 PPM 截图**：给 `app_test` 传一个输出路径参数时，它会真的建 GLFW 窗口 + OpenGL3 后端
渲染一帧并 `glReadPixels` 写出 P6 PPM，用于肉眼核对文件页外观。CI 不传该参数。

**live 模式**（需外部 SSH 服务，非 CI 默认）：

```sh
./build/system/app_test --live-tabs <port1> <port2> <user> <key>   # 两个真实 SSH 标签并存
./build/system/app_test --live-wsl                                  # Windows: 真实 WSL 标签
```

## 4. remote_test + run_ssh_test.py（集成，需 sshd）

`tests/run_ssh_test.py` 是编排器：在 `tempfile` 目录内用 `ssh-keygen` 生成 host/client/wrong
三套密钥，挑一个空闲回环端口，写临时 `sshd_config`（`PasswordAuthentication no`、
`UsePAM no`、`Subsystem sftp internal-sftp`、`StrictModes no`），起 `sshd -D -e`，就绪后调用
`remote_test <port> <user> <key> <root> <wrong_known_hosts>`。夹具里还预建 `source.fifo`
用于特殊文件测试。**全程不触碰 `/etc/ssh` 与用户 `authorized_keys`。**

前置：Python 3、`sshd`、`ssh-keygen`、一个 OpenSSH 允许登录的本地用户。启用：

```sh
cmake --preset system -DMRC_SSH_INTEGRATION_TESTS=ON
cmake --build --preset system && ctest --preset system    # 该用例超时 100s
```

`remote_test` 覆盖（均为真实 SSH/SFTP 往返）：

- **握手与信任**：两个并发 `Remote` 各自收到且只收到一次 host key 请求，互不阻塞；
  重连时已保存密钥被复用（不再询问）；指向 `wrong_known_hosts` 时必须报 `MISMATCH` 并拒绝。
- **终端**：`printf` 回显匹配，`resize(35,100)` 生效。
- **传输往返**：200KB 含 NUL 的二进制上传→列表校验→下载→逐字节比对；空文件往返。
- **覆盖确认**：已存在目标的 `Exists` 事件；`overwrite=true` 后完成（libssh2 < 1.11.1 时
  断言错误信息提到版本要求，原件保持不变）。
- **取消与不截断**（核心安全断言）：上传/下载中途 `cancel()` 后，
  目标文件**不存在或仍是原内容**；`.part` 临时文件不残留（遍历 root 检查扩展名）。
- **拒绝特殊文件**：对 fifo/symlink/目录分别上传与下载均报 `regular` 错误，且不产出目标。
- **源重校验**：确认覆盖后、执行前把源换成 symlink，必须再次拒绝，且远端原件未被改动。
- **失败路径**：本地父目录不存在、`RLIMIT_FSIZE` 造成写失败（Linux）、目标目录不可发布等
  情况下的错误上报，与"已有内容未被破坏"。
- **断连清理**：传输中 `disconnect()` → `Cancelled`，不留部分文件。
- **目录操作**：mkdir / rename / rmdir / unlink 往返。

> macOS 限制：系统 `sshd` 在非 root 下能认证并打开通道，但建立会话时会因
> `Attempt to write login records by non-root user` / `setaudit_addr failed` 放弃，PTY
> 永不打开，`remote_test` 会超时。因此 CI 在 macOS runner 上保持该开关关闭。

## 5. local_terminal_test（仅 Windows，ConPTY）

默认用例用 `DelayedBackend`（一个可控门控的假后端）与真实 PowerShell 混合：

- `test_nonblocking_lifecycle(true/false)`：人为阻塞 `start`（或 `resize`）后，断言
  **构造与 `stop()` 均在 1 秒内返回**，即 shell 启停/缩放不阻塞调用线程；启动慢时状态须为
  `Starting` 且期间输入被排队；关闭后假后端须收到清理信号。
- `test_start_failure`：启动失败必须返回错误而不是静默。
- `test_output_budget`：产出 100000 字节时，断言单次 `take_output()` **不超过 32KiB**
  且累计结果与原文完全一致（分帧不丢序不丢数据）。
- 真实 PowerShell：两个会话并存、Unicode 输出（`中文`）与 Unicode 输入往返、
  **会话隔离**（一方输出不出现在另一方）、`resize` 后经
  `$Host.UI.RawUI.WindowSize.Width` 确认为 100、关闭第二个不影响第一个、
  `exit` 后 `exit_code() == 0`。

```sh
local_terminal_test.exe                  # PowerShell 用例
local_terminal_test.exe --wsl Ubuntu     # 已安装发行版的真实交互 + resize
local_terminal_test.exe --wsl-immediate <dist>   # 启动后立即 resize 计时
local_terminal_test.exe --wsl-missing    # 不存在的发行版须以非零码退出
```

CTest 侧该用例超时设为 90s。

## 6. GUI 冒烟（--smoke-test）

`./mini-remote-client --smoke-test` 渲染 5 帧后退出，覆盖 GLFW 窗口创建、真实字体图集构建、
后端初始化与完整 `render_frame()` 路径。**需要窗口服务**：桌面登录会话直接跑；无头环境用
`xvfb-run -a`（CI 的 Linux 即如此）。它不验证视觉细节，只证明"能起、能画、不崩"。

## 7. 手工验证清单

自动化之外的回归项，改动渲染/输入相关代码后建议手测：

- 拖动窗口四角与四边改变大小：应流畅跟随，无 100ms 级迟滞（Wayland 尤其注意，
  见 [implementation.md §6](./implementation.md)）。
- 最大化/还原、跨屏（不同 scale）移动后 UI 与终端网格重排正确。
- 中文远端输出、vim/tmux 全屏程序、`ls --color`、starship 提示符图标。
- 大输出压力：`yes | head -n 100000`、`cat` 大文件时 UI 仍可响应，滚动回滚正常。
- 传输中关闭标签/断开连接、取消传输后目标文件完好。
- 首连指纹确认、改密钥后拒绝、known_hosts 落盘格式与权限（0600）。
- 窗口最小化后 CPU 占用下降（`glfwWaitEventsTimeout` 路径）。

## 8. 编写新测试的约定

- 断言式 `require(cond, "message")` + `std::exit(1)`，无第三方测试框架。
- **绝不写真实用户配置**：需要配置目录时用 `ConfigFixture` 风格重定向环境变量。
- UI 逻辑优先在无窗口 ImGui context 中组帧验证；只有必须走 GL 时才建窗口并写成可选路径。
- 需要网络时用一次性临时 sshd，并让其在 `finally` 中终止。
- 涉及平台专属能力时用 `#ifdef` 或独立可执行文件隔离（如 ConPTY 只在 Windows 目标里）。
