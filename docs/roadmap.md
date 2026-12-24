# Mini Remote Client 计划与路线图

本文汇总当前能力边界、已知的技术债与后续计划。单项功能的详细设计一旦成型应拆成
独立文档（如连接树改造见 [mrc-connection-tree-ui-plan.md](./mrc-connection-tree-ui-plan.md)）。
现状实现见 [architecture.md](./architecture.md) 与 [implementation.md](./implementation.md)。

## 1. 已完成里程碑

| 里程碑 | 内容 |
| --- | --- |
| 初版客户端 | SSH 终端 + SFTP 文件管理、密码/私钥认证、known_hosts 信任、传输队列 |
| 外观 | 字体发现与热替换、CJK/图标/符号 face 合并、UI scale 75%~200%、per-monitor DPI |
| 多会话 | 多个相互独立的 SSH 标签页；切换标签不影响其它连接与传输 |
| Windows 本地终端 | ConPTY PowerShell/WSL、WSL 发行版枚举、非阻塞启停、作业对象回收进程树 |
| 上下文菜单 | 终端右键 Copy/Paste |
| 资源图标 | 内嵌透明应用图标（Windows 资源 + GLFW 窗口图标） |
| Linux 支持 | Debian 13/GCC 14 验证；CI 增加 ubuntu-24.04（含 Xvfb 冒烟） |
| Wayland 拖拽性能 | 修复 configure 风暴导致的缩放迟滞（仅 Windows 注册刷新回调），见 implementation.md §6 |

## 2. 当前能力边界（刻意不做）

这些是设计选择而非缺陷，改动前需重新评估：

- **无 SSH agent、跳板机（ProxyJump）、keyboard-interactive/2FA、自动重连**。
- **传输仅单常规文件**：不做目录递归、符号链接、同步、断点续传。上传固定权限 0600，
  不保留源权限与时间戳。
- **无“先删再改名”降级**：远端覆盖只在 server 支持 posix-rename 时进行，否则保留原件报错。
- **终端非完全 conformant**：不支持 OSC 52 剪贴板、鼠标上报应用（vim 鼠标模式等）。
  全屏程序靠 libvterm 的 alt-screen 与按键模式，项目自身不写 ANSI 解析器。
- **不是加固的密钥存储**：密码不落盘、用后抹除，但不控制 OS 换页、剪贴板、第三方缓冲
  与进程转储。
- 本地目录的解析/扫描/排序已后台化，但**本地 create/rename/delete 仍在 UI 线程**；
  文件系统调用不可中断，挂载点无响应时可能拖慢退出。
- SSH 操作超时 8s，阻塞请求期间取消可能等满该时长；DNS 解析在 worker 内同步执行。

## 3. 近期计划

### 3.1 连接树与属性面板（已有详细设计）

参考 mRemoteNG 的信息架构，把当前“扁平标签 + 对话框”升级为可分组的连接树与属性面板。
方案、数据模型、迁移规则、分阶段实施与验收清单见
[mrc-connection-tree-ui-plan.md](./mrc-connection-tree-ui-plan.md)；
参考项目源码分析见 [mremoteng-ui-reference-analysis.md](./reference/mremoteng-ui-reference-analysis.md)。

阻塞此项的前置工作：配置文件格式需要一次性迁移到可分组的结构化格式，避免二次破坏兼容。

### 3.2 性能与响应

- **拖拽缩放进一步平滑**：Wayland 上按 configure 合并重绘（一帧只画一次），
  并考虑在拖拽期间降低终端重绘频率。
- **终端绘制增量**：当前每帧全量重绘所有可见 cell。可按 libvterm damage 或“行脏标记”
  只提交变化行，降低高刷新率/大窗口开销。
- **字体图集构建耗时**：首帧构建包含中文全量的图集，启动有明显耗时；考虑
  `GetGlyphRangesChineseSimplifiedCommon` 或分批烘焙/延迟构建。
- **本地文件操作后台化**：把 create/rename/delete 也移出 UI 线程，与扫描一致。

### 3.3 正确性与健壮性

- **resize 去抖与合流**：拖拽时终端网格高频变化，会向远端发大量 SIGWINCH。
  目前靠 worker 侧“单飞”合并，仍可在 UI 侧加约 100ms 去抖，减少 shell 重绘抖动。
- **known_hosts 跨进程一致性**：进程内已有 `host_mutex_` + `known_hosts_mutex` 两层串行化，
  但与外部 SSH 客户端同时写同一 known_hosts 时的竞争尚未处理（可能互相覆盖追加的条目）。
- **取消即时性**：长阻塞读期间无法响应取消；考虑更短的轮询粒度或分离等待超时。
- **终端渲染完整性**：光标遮挡、双宽度字符换行边界的选区复制精度、超宽字符回退。

### 3.4 可用性

- 传输完成后刷新目录列表会清空当前选中项；考虑保留选中。
- 无 “reconnect” 快捷动作，断连需重开对话框。
- 无会话日志/录制导出；无主题（仅浅色 + 少量色板）。
- 键盘可达性：多数操作仍依赖鼠标点击。

## 4. 中期候选

| 方向 | 说明 | 备注 |
| --- | --- | --- |
| SSH agent / 密钥复用 | 走 ssh-agent 或 Pageant，避免口令重复输入 | 需要平台适配层 |
| ProxyJump / 端口转发 | 跳板机连接、本地/远程端口转发 | libssh2 需手工编排通道 |
| 目录递归传输 | 含进度聚合与冲突策略 | 与“仅单文件”边界冲突，需先定策略 |
| 会话布局持久化 | 记录标签顺序、活动标签、窗口几何 | 现在 ImGui `IniFilename` 关闭 |
| macOS 分发 | 签名 .app bundle | 目前仅从构建目录运行 |
| 本地终端跨平台 | Linux/macOS 本地 shell（forkpty） | 当前仅 Windows ConPTY |
| 终端可配置项 | 字号、色板、光标形状、回滚行数 | 现为固定值 |
| 集成测试覆盖 macOS | rootless 方案或容器内 sshd 绕过 PTY 限制 | 目前 macOS 关闭该测试 |

## 5. 已知问题与风险

- **FetchContent 路径拼写敏感**：符号链接与真实路径混用会让 clangd 解析失败
  （详见 build.md §5）。缓解：约定单一调用路径。
- **README 与仓库不一致**：README 称 `build-deps/` 已附带 imgui/libssh2/libvterm
  tarball，但仓库历史中从未包含该目录，实际仍需下载。应修正为“可选预置”。
- **不可信字体文件**：`supported_terminal_font()` 只做基本 sfnt 结构校验，
  不等于完整验证；恶意构造的字体依赖 stb_truetype/stb_rect_pack 的健壮性。
  仅对用户明确指定的文件生效。
- **拖拽期资源放大**：高 DPI 大窗口下每帧绘制全部 cell，若同时发生字体重烘焙
  会形成尖峰；3.2 的增量绘制与图集缓存可缓解。
- **Wayland 平台差异**：GLFW 的 configure/damage 语义与 X11 不同，性能改动必须在
  Wayland 与 X11 两条路径分别验证（本项目已有实测基线）。

## 6. 优先级建议

1. 修正文档与仓库不一致（§5 第 2 条，成本极低）。
2. 终端绘制增量 + resize 去抖（直接改善交互流畅度）。
3. 连接树与属性面板（§3.1，已有设计，价值最高但工作量最大，先做数据模型迁移）。
4. 字体图集启动耗时优化。
5. SSH agent / ProxyJump 等连接能力扩展。

## 7. 维护约定

- 任何改动渲染、输入或平台相关代码的 PR，需同时更新
  [testing.md §7 手工验证清单](./testing.md)中对应项的验证结果。
- 新增依赖必须走 `cmake/` 模块的“系统优先 + 固定版本 + SHA-256”模式，
  并同步 README 与 build.md 的依赖表。
- 性能类改动应附测量方法与数据（参考 Wayland 拖拽修复：给出每轮 configure 数量、
  每帧毫秒与等效帧率），避免只凭主观描述。
