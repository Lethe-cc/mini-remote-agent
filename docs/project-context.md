# 项目背景

## 基本信息

- 项目名称：mini-remote-agent（可执行文件 Mini Remote Client，简称 MRC）
- 一句话目标：C++20 桌面 SSH 终端与 SFTP 客户端（Dear ImGui + GLFW/OpenGL + libssh2 + libvterm）
- 技术栈：C++20 / CMake 3.22+ 与 Ninja presets / CTest / Dear ImGui；Windows 侧含 ConPTY 本地终端

事实来源是 [README](../README.md) 与 [docs/](./README.md) 各文档；本节只做摘要，细节以那些文档为准。

## 用户与场景

需要在 Linux、macOS 与 Windows 上手动连接少量 SSH 服务器的开发者与运维人员：一个窗口内完成
交互终端（ANSI 颜色、alt-screen、UTF-8/CJK、滚动回看 5000 行、选择与剪贴板）、多标签独立会话，
以及单文件的上传下载与远端目录管理。Windows 还用于本地 PowerShell/WSL 标签。

不是给自动化脚本用的库，也不是大规模会话编排工具。

## 范围与非目标

已交付能力（详见 README Features）：密码与私钥认证（含加密私钥）、PTY 终端、独立 SSH/SFTP
线程与连接、首次指纹确认与 known_hosts、传输队列与进度、取消不截断目标、本地/远端目录浏览、
外观（字体发现与热替换、CJK face 合并、UI scale、per-monitor DPI）、Windows 本地终端、
内嵌应用图标、Linux Wayland 拖拽性能修复。

**刻意不做**（改动前需重新评估，见 [roadmap §2](./roadmap.md)）：SSH agent、ProxyJump、
keyboard-interactive/2FA、自动重连；目录递归/符号链接/断点续传传输；posix-rename 之外的覆盖
降级；OSC 52 与鼠标上报应用（vim 鼠标模式）；加固的密钥存储（密码不落盘但不管控换页与转储）。

## 约束

- 平台与工具链：Linux（Debian 13 / GCC 14 已验证）、macOS（需 Xcode ≥ 26 的 libc++ 提供
  `std::jthread`/`std::stop_token`）、Windows（VS/MinGW，ConPTY 需 Win10 1809+）。
- 线程模型不可妥协：UI 线程绝不做阻塞 I/O，worker 绝不回调 UI；本地 create/rename/delete 仍在
  UI 线程属于已知例外与限制。
- 依赖解析：`cmake/*.cmake` 先找系统库，否则用固定 tarball + FetchContent 并校验哈希；不引入
  新的依赖获取方式，不擅自新增第三方依赖。
- 安全：host key 校验先于认证；密钥变化拒绝；传输走临时文件；上传固定权限 0600。
- CI：`.github/workflows/build.yml` 在 ubuntu-24.04 上按 `system`/`bundled` preset 跑
  configure → build → ctest → Xvfb 冒烟；macOS 作业暂时移出矩阵。
- 集成测试 `MRC_SSH_INTEGRATION_TESTS` 在 CI 保持关闭（macOS 非 root 无法让 sshd 建 PTY 会话）。

## 成功标准

- 自动化：`ctest --preset <preset>` 全绿（`terminal`、`app`，Windows 另有
  `local_terminal`、`remote`），构建在 `-Wall -Wextra -Wpedantic -Werror` 下干净通过。
- GUI：`./build/<preset>/mini-remote-client --smoke-test` 渲染 5 帧后正常退出（需可用窗口服务）。
- 手工验证清单见 [docs/testing.md](./testing.md)；行为变更须同步更新对应文档小节。
- 业务验收以真实连接与传输为准，基线文档检查通过不构成业务通过。

## 项目状态

已完成初版客户端与多个里程碑（见 [roadmap §1](./roadmap.md)），正在进行连接树与属性面板改造
（[mrc-connection-tree-ui-plan.md](./mrc-connection-tree-ui-plan.md)）。本文件由 ai-lab 采纳流程
生成并据现有文档填写，未新增任何未确认的需求；若与 README/docs 冲突，以那些文档及代码为准，
并请顺手修正本文件。
