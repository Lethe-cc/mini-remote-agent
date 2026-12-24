# 文档索引

Mini Remote Client（MRC）的设计与实现文档。功能使用方式请看
[README](../README.md)。

| 文档 | 内容 | 适合谁 |
| --- | --- | --- |
| [architecture.md](./architecture.md) | 模块划分、对象所有权、线程模型、事件数据流、启动帧循环、配置存储、平台差异 | 新贡献者、需要理解整体结构时 |
| [implementation.md](./implementation.md) | 各子系统的具体算法与取舍：终端仿真、SSH/SFTP、host key、传输原子性、ConPTY、字体图集、窗口缩放、后台扫描 | 修改某个子系统前 |
| [build.md](./build.md) | CMake 目标结构、依赖解析策略、preset、离线构建、警告策略、CI、分发 | 配置构建或新增依赖时 |
| [testing.md](./testing.md) | 测试矩阵、各测试覆盖点、集成夹具、GUI 冒烟、手工验证清单、写测试的约定 | 提交改动前后 |
| [roadmap.md](./roadmap.md) | 已完成里程碑、能力边界、近期/中期计划、已知问题与优先级 | 规划下一步工作时 |
| [reference/mremoteng-ui-reference-analysis.md](./reference/mremoteng-ui-reference-analysis.md) | 参考项目 mRemoteNG 的界面源码分析 | 做连接管理 UI 改造时 |
| [mrc-connection-tree-ui-plan.md](./mrc-connection-tree-ui-plan.md) | 连接树与属性面板改造的详细计划（数据模型、迁移、分阶段、验收） | 实施该改造时 |

## 阅读顺序建议

1. 先读 README 的 Features 与 Usage，了解产品范围。
2. 读 architecture.md 建立整体心智模型，尤其是**线程模型**与**事件队列**这两条主线：
   MRC 的核心设计原则是"UI 线程绝不做阻塞 I/O，worker 绝不回调 UI"。
3. 按要改的子系统跳读 implementation.md 对应小节。
4. 动手前看 build.md 选好 preset，改完按 testing.md 验证。

## 文档维护约定

- 文档描述**当前实现**。行为改变时同步更新对应小节；尚未实现的想法写进 roadmap.md，
  不要混进 architecture/implementation。
- 性能类结论需附测量方法与数据，避免只留主观描述。
- 与代码强绑定的细节（常量、上限、超时、版本要求）在文档中直接给出数值，
  并在代码改动时一起核对。
- 平台差异同时体现在 architecture.md §8 的表格与 implementation.md 的对应小节。
