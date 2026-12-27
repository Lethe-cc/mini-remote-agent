# Mini Remote Client 实现细节

本文记录各子系统的具体算法、协议处理与关键取舍，回答"为什么这样实现"。
模块边界与线程模型见 [architecture.md](./architecture.md)。

## 1. 终端仿真（terminal.cpp/.hpp）

`Terminal` 是 libvterm 的薄封装，运行在 UI 线程，自身无锁。

### 1.1 初始化

构造时 `vterm_new(rows, columns)`，开启 UTF-8，注册三类回调：

- `vterm_output_set_callback`：远端→本地的"应有回显/响应"字节进入 `output_`（UI 取走转发给 SSH）。
- `sb_pushline`：主屏滚出的行进入回滚缓冲 `history_`（`std::deque<std::vector<VTermScreenCell>>`，上限 5000，超出 `pop_front`）。
- `movecursor` / `settermprop`：跟踪光标可见性与 alt-screen 状态。

默认前景/背景色用 `vterm_state_set_default_colors` 设为深灰底浅色字，与绘制端一致。
`vterm_screen_enable_altscreen(1)` 让 vim/tmux 等全屏程序走独立屏幕。

### 1.2 输入与粘贴

`key()`/`character()` 直接映射到 `vterm_keyboard_key`/`unichar`。`paste()` 用
`vterm_keyboard_start_paste` 包裹逐字节写入（即 bracketed paste），并**主动剔除 `\x1b`
和 `\0`**——防止粘贴内容里夹带的转义序列被当作控制指令注入。

### 1.3 网格与取色

`resize()` 会先 `clamp(rows∈[2,300], columns∈[2,500])` 再 `vterm_set_size`。UI 依据可用
像素 ÷ 单格尺寸推导行列；尺寸变化即触发本地 `Terminal::resize` 与远端 `Remote::resize`。

`cell(row,column,scroll)` 是绘制/复制的核心，处理三种来源：

1. `scroll>0` 且目标行落在回滚区：`source = row - scroll < 0`，从 `history_` 末尾倒读。
2. 正常屏幕区：`vterm_screen_get_cell`。
3. alt-screen 下强制 `scroll=0`（无回滚语义）。

取回后统一 `vterm_state_convert_color_to_rgb` 归一化前景/背景，并按 `attrs.reverse`
交换；`conceal` 属性在绘制阶段抑制字符显示。`visible_text()` 逐格调 `cell()` 拼出可复制文本
（跳过 `UINT32_MAX` 占位、空格化空 cell、`conceal` 不产出）。

`utf8()` 是手写的 codepoint→UTF-8 编码器（1~4 字节），避免依赖外部转换库。

## 2. SSH/SFTP（remote.cpp/.hpp）

### 2.1 连接与鉴权

`Connection::open` 流程：

1. `getaddrinfo`（`AF_UNSPEC`）解析后逐个地址尝试非阻塞 `connect` + `select`，
   总截止 `deadline = now + 8s`；`stop_token` 触发即放弃（可取消）。
2. `libssh2_session_init`，设 blocking + 8s 超时，握手。
3. `verify()` 校验 host key（见下）。
4. 有私钥走 `libssh2_userauth_publickey_fromfile`（支持加密私钥口令），否则密码认证。
5. `SecretsGuard` 析构 + 认证后立即 `erase_secret` 抹除 password/passphrase。

每个 `Remote` 用静态 `RemoteRuntime` 保证 `libssh2_init`/`WSAStartup` 只发生一次。

### 2.2 Host key 信任模型

`verify()` 读 OpenSSH 格式 known_hosts，用 `libssh2_knownhost_checkp` 比对（raw +
plain + 按密钥类型掩码）：

- **MATCH**：放行。
- **MISMATCH**：直接抛错拒绝，绝不降级——"先验证再改 known_hosts"。
- **NOTFOUND**：发 `HostKey` 事件（含 SHA-256 十六进制指纹），在 `trust_decision_` 上
  条件等待用户决定；拒绝即抛错，接受则二次 `checkp`（防竞态下他人已写入）后
  `libssh2_knownhost_addc` 落盘。

落盘用 **临时文件 + rename 原子替换**：先写 `<path>.mrc-<rand>.part`，非 Windows
`permissions(0600)` 再 `rename`；Windows 用 `MoveFileExW(REPLACE_EXISTING)`。非标准端口
记录为 `[host]:port`。known_hosts 读写受两层锁保护：`Remote::host_mutex_` 串行化同一会话内
两条连接的校验，`remote.cpp` 内的进程级 `known_hosts_mutex` 进一步串行化不同 `Remote`
（不同标签）之间的文件访问。

```plantuml
@startuml
title Host key 校验与首连信任流程（Remote::Connection::verify）
start
:锁 host_mutex_ + known_hosts_mutex;
:读 known_hosts（OpenSSH 格式）;
:libssh2_knownhost_checkp 比对服务器密钥;
switch (checkp 结果)
case (MATCH)
  :放行，直接返回;
  stop
case (MISMATCH)
  :抛出 HOST KEY MISMATCH\n**拒绝连接，不降级**;
  stop
case (NOTFOUND)
endswitch
:释放数据库锁;
:emit(HostKey 事件)\n含 SHA-256 十六进制指纹;
:在 trust_decision_ 上条件等待 UI 决定;
if (用户选择) then (拒绝 / 断连 / stop)
  :抛出 "Host key not trusted";
  stop
else (信任)
endif
:重新加载数据库再 checkp（防并发写入竞态）;
if (已被别人写入?) then (是)
  :返回;
  stop
endif
:knownhost_addc + 写临时文件(0600);
:rename/MoveFileExW 原子替换 known_hosts;
stop
@enduml
```

### 2.3 terminal worker

打开 channel → `request_pty_ex("xterm-256color", columns, rows)` → `shell` → 切非阻塞。
主循环每轮：

- 在 `mutex_` 下：若发送缓冲 `pending` 空则搬运 `input_`；若尺寸变化则记录目标并置 `resizing`。
- **resize 单飞**：`request_pty_size` 返回 `EAGAIN` 时保持 `resizing` 直到成功，避免拖拽时
  每帧发一个 SIGWINCH；成功后才更新本地 `rows/columns`。
- 写 `pending`、读两条流（stdout/stderr，`stream<=1`）转 `TerminalData`。
- `channel_eof` 即退出；无数据时 `wake_.wait_for(8ms)` 让出 CPU 同时保持低延迟。

```plantuml
@startuml
title terminal_worker 主循环（连接建立后）
start
:open channel → request_pty_ex("xterm-256color") → shell;
:session 切非阻塞 · emit(Status Connected);
while (!stop_requested?) is (yes)
  partition "锁 mutex_" {
    if (pending 为空?) then (yes)
      :pending = 搬运 input_;
    endif
    if (rows_/columns_ 变化 且 !resizing?) then (yes)
      :记录目标尺寸, resizing = true;
    endif
  }
  if (resizing?) then (yes)
    :request_pty_size(目标);
    if (返回 EAGAIN?) then (是)
      :保持 resizing，下轮重试\n(**单飞**：拖拽期间只追最新尺寸);
    else (否)
      :check → 更新本地 rows/columns\nresizing = false;
    endif
  endif
  :channel_write(pending) 部分写续传;
  :读 stdout/stderr 两流 → emit(TerminalData);
  if (channel_eof?) then (yes)
    break
  endif
  :wait_for(8ms) 或 input_ 非空即醒;
endwhile (no)
:emit(Closed) · terminal_running_=false;
stop
@enduml
```

### 2.4 files worker 与作业队列

worker 阻塞等 `jobs_` 非空，取出后 `execute()`；异常转成该 job 的 `Error` 事件而不终止线程。
断连时把队列中剩余 job 全部标记 `Error("Disconnected")`。队列上限 64（`enqueue` 拒绝更多）。

`Operation::List` 先 `realpath` 再 `opendir/readdir`，产出 `Directory` 事件（含规范化路径
与 `FileEntry` 列表）。`{Event id}` 机制让 UI 只接受"自己最新请求"的结果（`listing_id_`
匹配），丢弃被后续请求取代的旧列表。

### 2.5 传输的原子性与安全

上传/下载（`execute` 的 else 分支）是最讲究的部分：

- **仅允许常规文件**：本地源 `symlink_status` 必须是 regular file；远端 `lstat`/`fstat`
  必须是 regular——**符号链接与特殊文件一律拒绝**，不跟随。
- **临时文件写入**：上传写远端 `job.remote + .mrc-<rand>.part`，下载写本地
  `job.local + .mrc-<rand>.part`。这样取消或崩溃都不会截断目标原文件。
- **overwrite 确认**：目标已存在且 `!overwrite` 时发 `Exists` 事件并返回，UI 询问后再带
  `overwrite=true` 重新入队。
- **发布策略**：
  - 上传且 overwrite：`posix_rename_ex`（server 需支持 posix-rename，libssh2≥1.11.1），
    否则保留原件并报错——**无"先删后 rename"降级**。
  - 上传非 overwrite：普通 `rename_ex` 发布（`EXCL` 创建本就不会覆盖）。
  - 下载非 overwrite：`create_hard_link(temp→local)` 发布。用硬链接而非 rename，是为了
    **在目标不存在时才原子落地**，规避"检查—创建"竞态；不支持硬链接的文件系统（FAT）安全失败。
  - 下载 overwrite：直接 rename/MoveFileEx 替换。
- **背压与进度**：64KiB 分块；每 >100ms 发一次 `Progress`，`emit` 内按 id 覆盖上一条，
  队列里始终只有一条最新进度。
- **取消**：每块前后 `cancellation()` 检查 `cancelled_id_`/stop_token；异常路径清理临时文件
  （远端 `unlink`、本地 `remove`）。

```plantuml
@startuml
title 上传作业生命周期（下载镜像对称；目标改为本地临时文件）
start
:校验源 = 常规文件\n(symlink_status, 拒绝 symlink/fifo/目录);
:lstat 远端目标;
if (目标已存在 且 !overwrite?) then (是)
  :emit(Exists) → UI 询问;
  :用户确认后带 overwrite=true 重新入队;
  stop
endif
:打开远端临时文件 <remote>.mrc-<rand>.part\n(FXF_CREAT|EXCL, 0600);
repeat
  :读本地 64KiB 块;
  if (cancelled / stop?) then (是)
    :抛 "Cancelled";
    break
  endif
  :sftp_write 全量补写;
  :每 >100ms emit(Progress)（按 id 覆盖旧值）;
repeat while (未到 EOF?) is (yes)
->EOF;
:close 临时文件;
if (overwrite?) then (是)
  :posix_rename 原子覆盖\n(libssh2<1.11.1 或 server 不支持 → 报错保留原件);
else (否)
  :rename_ex 发布（EXCL 保证不覆盖）;
endif
:emit(Done);
stop
@enduml
```

任何一步失败（含取消）都会走 catch：关句柄、`unlink` 远端/删除本地临时文件后重抛，
**目标原件从不被截断**——这是"取消不毁文件"承诺的来源。

## 3. 应用层事件汇聚（app.cpp::Session::events）

`Session::events()` 每帧最先执行，把后端事件翻译为 UI 状态。分三条路径：

- **本地终端**：`take_output()`→`feed`；`take_snapshot()` 更新状态机（Starting/Running
  → 连接态，Exited/Failed → 断连并可能报错）。启动 10s 无输出时提示"仍在等待 shell"。
- **远程**：先 `local_directory_.poll()` 取最新本地目录（id 匹配才采用），再遍历
  `remote_.poll()` 按 `EventType` 分派：HostKey→prompt 队列、Status→连接态、
  Directory→列表、Progress/Done/Exists/Error→传输表、Closed→断连（若 `!running()` 调
  `disconnect()` 完整收尾）。最后把 `terminal_.take_output()` 送 `remote_.send`。

`Done` 会顺带 `refresh_local()` 与刷新远端目录，让传输完成后两端列表即时反映。

### 3.1 断连、身份遗忘与空标签丢弃

`disconnect()` 关闭连接、清文件列表/传输、清 prompt 队列，并调 `clear_terminal_view()`
（`terminal_.reset()` + 复位滚动/选区）。未发起过连接的标签（`connected_once_ == false`）在连接对话框以任意方式关闭
（标题栏 ✕ / 断连自动关闭）时置 `discard_requested_`，`App::draw` 帧末统一
`std::erase_if` 移除并夹紧 `active_tab_`；Connect 成功或后台失败都算"发起过"，
标签保留以便查看错误与重试。`forget_identity()` 较精细：只有当磁盘 profile
确实等于当前 host/user/port 时才重写清空——避免误删他人/其它标签保存的身份；写失败则
删除陈旧 profile。断开对话框自动关闭（`close_settings_dialog_=true`）。

### 3.2 终端渲染

`terminal_view()` 在子窗口内以等宽字体逐格绘制：

- 由 `CalcTextSize("M")` 与行高得到 `cell_size`，据可用区推导 `rows/columns` 并在变化时 resize。
- 选区以"线性 cell 索引"记录（`selection_start_/end_`），鼠标按下/拖动经 `mouse_cell()`
  换算；绘制时对覆盖范围叠加半透明矩形。
- 每格先画背景矩形，再画字符（bold 以 +0.5px 重绘模拟加粗，underline 画底线）。
- 光标仅在主屏、`scroll==0`、连接态且 `fmod(GetTime(),1.2)<0.8` 时画方框，实现闪烁。
- 右键 `BeginPopupContextItem` 提供 Copy/Paste；Ctrl+Shift 或 Super 组合快捷键处理复制/粘贴/翻页。

### 3.3 外观与字体热替换

`apply_terminal_font()` 只记录 `pending_font_path_`；真正的 `load_terminal_font()` 与
`terminal_font_` 切换推迟到 `apply_pending_font()`，在 `ImGui::Render()` **之后**执行——
避免在帧中途改动字体导致同一帧内新旧字体混用。字体构建见 §5。

## 4. 本地终端（local_terminal.cpp，仅 Windows）

### 4.1 ConPTY 搭建

`LocalTerminal::start` 通过 `GetProcAddress` 动态取
`CreatePseudoConsole/ResizePseudoConsole/ClosePseudoConsole`（缺失即提示需 Win10 1809+）：

1. 两对匿名管道充当 PseudoConsole 的输入/输出端。
2. `CreatePseudoConsole(dimensions)`。
3. `CreateJobObject` + `KILL_ON_JOB_CLOSE`——宿主退出/关闭标签时整棵进程树被回收。
4. `ProcThreadAttributeList` 挂 `PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE`。
5. `CreateProcessW(..., CREATE_SUSPENDED, STARTUPINFOEX)`：PowerShell 加 `-NoLogo`，
   WSL 加 `--distribution <name>`（`quote_argument` 严格转义）。`STARTF_USESTDHANDLES`
   且把标准句柄设为 `INVALID_HANDLE_VALUE`，防止宿主句柄污染 ConPTY 控制台句柄。
6. `AssignProcessToJobObject` 后才 `ResumeThread`——避免进程在纳入 job 前抢跑。

reader 线程 `ReadFile(p.output)`→`output_queue`（>4MiB 时等待 UI 消费，形成背压）；
writer 线程从 `input_queue` 取块 `WriteFile(p.input)`，部分写时循环补写。

### 4.2 非阻塞包装

`AsyncLocalTerminal` 把 `LocalTerminal::start` 丢到 detach 线程，UI 绝不因 shell 启动/
 resizing/关闭而卡住。二者通过 `State`（mutex + 条件变量）交换 `snapshot`、`input` 队列、
`output` 与待处理的 `size`。`take_output()` 每帧最多返回 32KiB（`frame_limit`），超出
留在 `state->output` 下帧继续，防止一次 `cat` 大文件冻结渲染。WSL 发行版枚举读
`HKCU\...\Lxss` 注册表的 `DistributionName`，去重排序。

```plantuml
@startuml
title AsyncLocalTerminal 状态机（snapshot.state，UI 每帧 take_snapshot 读取）
[*] --> Starting : 构造：detach 线程开始 start()
Starting --> Running : backend->start 成功
Starting --> Failed : start 返回 false / 抛异常\n(记录 error，UI 显示 "Failed to start")
Running --> Exited : backend->running() == false\n(携带 exit_code；非零码时 UI 追加 error)
Running --> Stopped : UI 调 stop()（关标签/断连）
Starting --> Stopped : UI 调 stop()
Failed --> [*]
Exited --> [*]
Stopped --> [*]
note right of Running
  运行期间 State 上的双向数据：
  UI→线程: input 队列(≤1MiB) / size 请求
  线程→UI: output(取帧≤32KiB) / snapshot.error
end note
@enduml
```

## 5. 字体图集（app.cpp 顶部 + font_catalog.cpp）

`load_terminal_font_impl` 分层合并多张 face（ImGui `MergeMode`：只补主字体缺的字形，
保留主字体 Latin 度量）：

1. **主字体**（monospace）：`MRC_FONT` 覆盖 → 候选（DejaVu Sans Mono、Liberation Mono、
   Menlo、Consolas）。
2. **CJK**：`MRC_CJK_FONT` → Noto/WenQuanYi/PingFang/Hiragino/STHeiti/Songti/msyh 等。
3. **图标字体**：`MRC_ICON_FONT`（`none` 关闭）否则扫描用户字体目录里的 Nerd/Powerline
   字体，补 starship/powerlevel10k 的私用区图标。
4. **符号字体**：Apple Symbols / DejaVu Sans / Segoe UI Emoji 覆盖剩余符号块。

Appearance 对话框提供 **Font size (pt)**（10~32，默认 17）：`load_terminal_font*`
全部接受 size 参数，主/CJK/图标/符号各 face 以同一字号合并；应用后重建图集，终端网格按
新 cell 尺寸自动重算行列（`terminal_view()` 由 `CalcTextSize("M")` 推导）。字号与字体、
UI scale 一并存进 `appearance.txt` 第三行；旧格式两行文件按默认 17pt 加载。

`terminal_glyph_ranges` = `GetGlyphRangesChineseFull` + 显式补充箭头/技术/制表符/块元素/
几何/符号/dingbat/私用区块。glyph ranges 在 1.92 只是预加载提示（真正按需烘焙）。所有
候选先做存在性检查——**ImGui 对缺失字体文件会 assert**。每个文件用 `MRC_FONT`/`MRC_CJK_FONT`
等环境变量覆盖，落盘在 `appearance.txt`。

`supported_terminal_font()`（font_catalog）手写解析 sfnt：识别 `ttcf`/`0x00010000`/OTTO/true
签名，遍历表目录取 cmap/head/hhea/hmtx/glyf/loca/CFF，校验偏移长度不越界，检查 cmap 存在
可用的 Unicode 子表（format 0/4/6/12/13）。这是基本格式校验，非对不可信字体的完整验证。

Appearance 下拉框的候选列表由 `terminal_font_options()` 提供，三平台都做真实扫描：
Windows 读注册表 + 字体目录；Linux 递归扫描 `/usr/share/fonts`、`/usr/local/share/fonts`、
`$XDG_DATA_HOME/fonts`（未设时 `~/.local/share/fonts`）与 `~/.fonts`；macOS 扫描
`/System/Library/Fonts`、`/Library/Fonts` 与 `~/Library/Fonts`。逐文件扩展名过滤 + sfnt
校验 + canonical 去重，同名不同路径的条目在显示名后追加所在目录。列表只在下拉框首次
展开时构建一次（约 75~155ms，本机 2600+ 字体实测），不在帧循环内。

## 6. 渲染帧与窗口缩放（main.cpp）

见 [architecture.md §5](./architecture.md) 的固定帧顺序。要点：

- `glfwSwapInterval(1)` 开启垂直同步，空闲时锁到显示器刷新率。
- **窗口刷新回调只在 Windows 注册**：Wayland 上 configure 事件会在 `glfwPollEvents()`
  内部同步触发回调，而每次回调的 `glfwSwapBuffers` 阻塞等一个合成器帧；拖拽角时的 configure
  风暴使每轮循环渲染/等待多次，实测 8 个 configure 时从 16.7ms/轮恶化到约 152ms/轮（60fps→7fps）。
  Wayland/macOS 主循环本就每帧重绘，故不注册。Windows 保留是因为窗口可能在无输入时被动变脏。
- Windows DPI：每帧 `glfwGetWindowContentScale`，变化超 0.01 时按比值 `ScaleAllSizes` 并更新
  `FontScaleDpi`；另有 `Session::apply_ui_scale()`（75%~200%）做用户级缩放。
- 窗口最小化（`GLFW_ICONIFIED`）时用 `glfwWaitEventsTimeout(0.1)` 替代忙轮询。

## 7. 后台目录扫描（LocalDirectory）

```plantuml
@startuml
title LocalDirectory 单槽请求（generation_ 只留最新）
start
partition "UI 线程" {
  :refresh_local(path);
  :request(): ++generation_, pending_ = {id,…}\n(旧 pending 被直接覆盖), notify;
}
partition "扫描线程" {
  :wait(pending_ 有值);
  :取出并清空 pending_;
  :canonical(path) → 逐条目 symlink_status;
  while (还有条目?) is (yes)
    if (stop 或 id != generation_?) then (是)
      :丢弃本次扫描;
      detach
    endif
    :收集 FileEntry;
  endwhile (no)
  if (id == generation_?) then (是)
    :排序后写 result_;
  else (否)
    :过期结果，丢弃;
  endif
}
partition "UI 线程（下一帧）" {
  :events(): poll() 取走 result_;
  if (result.id == local_listing_id_?) then (是)
    :更新列表/路径, local_listing_=false;
  else (否)
    :被更新请求取代，忽略;
  endif
}
stop
@enduml
```

单请求槽设计：`request()` 递增 `generation_` 覆盖 `pending_`；worker 扫描时若 `result.id !=
generation_`（有更新请求到来）则丢弃当前结果。`poll()` 用 `std::exchange` 取走 `result_`。
扫描用 `symlink_status` 区分 symlink/directory/regular 并记录大小，失败保留上一次目录与列表。
仅最新请求更新 UI，符合"拖动/快速切换目录时不被旧结果干扰"。

## 8. 内存与生命周期安全

- 密钥字符串（`std::array<char,N>` 缓冲）用 `wipe()`（volatile 写零）清除。
- `Session` 保存/加载用 `std::quoted`，读取时严格校验字段与取值范围（port、auth mode）。
- FetchContent 的 `_src` 目录不纳入版本控制；`/build*` 与 `imgui.ini` 在 `.gitignore`。
