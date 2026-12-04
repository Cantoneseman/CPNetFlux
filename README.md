# CPNetFlux

最新验收：已形成[受控上机候选](docs/release/R770_FIELD_TRIAL_CANDIDATE.md)及[上机说明](docs/release/R770_FIELD_TRIAL_RUNBOOK.md)。阶段80五对1GiB CP30.80/GridFTP12.10Gbps；阶段85完整234任务/1807.62秒及六项跨机故障分别通过；[阶段86](docs/tasks/2026-11-13-field-trial-tls-closeout-86-result.md)已补齐真实重启前后TLS/完整树验证，复合验收通过。运行程序不变，历史FAIL保留；RX/TX已恢复1024/1024，凭据与payload清理。仅限定内存TCP候选，不代表持续31G、磁盘持久化、加密吞吐或100G/生产ready。下一步进行新现场准入，不启动新的性能扫描。

历史实测：[阶段75](docs/tasks/2026-11-12-field-trial-comparison-75-result.md)1GiB五对中位CP31.075/Grid12.352Gbps；[阶段77](docs/tasks/2026-11-13-field-trial-continuation-77-result.md)dense各3次0.399/0.945秒、tiny各3次3.504/2.561秒，mixed文件全对但空目录丢失。上述为旧运行时成绩，不能搬到新二进制。临时RX4096已恢复1024，阶段77现场已清理；新窗口需重新准入，不启动吞吐参数扫描。

历史开发补项：[阶段68：工作租约迁移恢复修复](docs/tasks/2026-11-12-whole-file-retry-68-result.md)。双端各156/156相关回归通过，原512B故障场景6/6复核；[阶段67：默认关闭端口计划](docs/tasks/2026-11-12-tcp-source-plan-67-result.md)完成一次1MiB实际四队列映射。该阶段未新增性能成绩；其后1GiB验收已由阶段69执行并失败，下一步以页首为准。当前验收结论以页首为准。

历史诊断：[阶段66：RX队列聚集隔离对照](docs/tasks/2026-11-12-rss-queue-control-66-result.md)。同速四流分散队列时OOB/missed为0；集中单队列触发各+310并停止。没有新增CP性能成绩，下一步验证软件TCP连接布局及恢复/端口复用；正式比较仍NO-GO、稳定性未开始、上机NOT_READY。

前序观测交付：[阶段65：连接/接收队列观测补全](docs/tasks/2026-11-12-rss-flow-evidence-65-result.md)。12条低速probe的RSS预测全部验证；V3实际端口及最后CPU/NAPI已实现，双端各5项回归、一次0字节跨机功能核验通过。没有新增吞吐成绩，OOB因果尚未关闭；比较、稳定性和上机状态仍以下列阶段64失败边界为准。

当前交付复核：[阶段64正式比较中止](docs/tasks/2026-11-12-field-trial-comparison-64-result.md)：固定版本仅1/5完整有效配对，第2对CP在R1触发OOB/missed各+1275；比较NO-GO、稳定性未开始、上机NOT_READY。代码与既有工程闭环保持，不发布速度倍数或稳定40G。

开发闭环已验收：[阶段60结果](docs/tasks/2026-11-12-field-trial-closeout-60-result.md)。双端相关278项通过；后续比较/稳定性状态以阶段64为准。

CPNetFlux 面向超算中心节点间科学数据传输，提供分块校验、断点恢复和目录编排。运行时统一使用 V3 执行器、数据协议与工作租约；提供 GridFTP 风格控制接口及 CPNetFlux framed data channel，不是完整 GridFTP 实现。数据面支持 TCP 和显式选择的原生 RDMA SEND/RECV，控制面为 TCP/TLS。

## 当前入口

当前按[阶段60](docs/tasks/2026-11-12-field-trial-closeout-60.md)保持性能、补齐开发闭环，并依次进行新版GridFTP对比和稳定性测试；实际测试完成前不宣称上机ready。

- [性能路线图](docs/ROADMAP.md)：当前状态、推荐配置、未通过的门和下一项工作；当前性能以此页链接的固定提交结果为准。
- [双站点配对与部署](docs/release/SITE_PAIRING_RUNBOOK.md)涵盖首次配对、目录授权、证书续期和密钥更换。
- [文档导航](docs/README.md)：设计、执行配置、环境、安全边界和历史实验结果。
- [开发规则](AGENTS.md)：单人串行开发、版本同步、验收、提交与 GitHub 备份要求。

当前主线是[完整 V3 大文件性能里程碑](docs/tasks/2026-11-10-v3-large-file-milestone-35.md)：256 KiB DATA与有界TCP接收缓冲已实现；[Milestone35的1 GiB完整任务](docs/tasks/2026-11-10-v3-large-file-milestone-35-result.md)分别获得中位27.33→35.82 Gbps、34.11→36.95 Gbps，保持显式实验选项。[M1-41结果](docs/tasks/2026-11-11-v3-large-file-m1-41-result.md)记录8 GiB矩阵首个control任务因host swap资源门中止，没有完整吞吐样本；8GiB正式门由[M1-44结果](docs/tasks/2026-11-11-v3-large-file-m1-44-result.md)通过：组合配置中位34.16Gbps；M1-41仍不重跑。

[Task48源码核验](docs/tasks/2026-11-11-v3-rx-oob-driver-source-audit-48-result.md)确认mlx5的rx_out_of_buffer为聚合计数，没有逐RQ/流归属；[Task49](docs/tasks/2026-11-11-v3-rx-lane-diagnostic-49-result.md)的单路pwrite样本仍出现OOB/missed +171。[Task50与本阶段收尾](docs/tasks/2026-11-11-v3-sender-pacing-50-result.md)已完成显式、默认关闭的有界发送准入机制及回归。唯一1GiB四路TCP/tmpfs样本28.221Gbps，内容、资源和网络观察窗口通过，但未达40Gbps正式矩阵准入，未运行新8GiB矩阵；该单次结果不能与历史8GiB成绩直接算收益或退化。候选仅保留诊断能力，不作为性能推荐。

Task50历史阶段状态为ENGINEERING CLOSED / M2 OPEN；40–50、70–85/100Gbps与长期稳定性仍未验收。原生RDMA优化继续暂停，仅完成重启价值、MR内存预算与数据所有权条件评估；统一工作单元/预算采样/策略记忆保持DEFERRED。冻结配置、精确版本、回归及下一步条件见[Task50结果](docs/tasks/2026-11-11-v3-sender-pacing-50-result.md)。

最新[Task58 / 有界8GiB与正式M2](docs/tasks/2026-11-12-v3-private-m2-58-result.md)：矩阵驱动和有界后端已实现；唯一正式尝试在源准备时因host swap-out +1页停止，尚未网络传输、无新增有效吞吐。已补物理空闲内存分配前保护，两端最终专项各8项通过；M2资源门仍未通过，不重跑。历史[Task57](docs/tasks/2026-11-12-v3-private-setup-57-result.md)的1GiB完整目标40.865Gbps只作单次可行性准入，正式性能以[路线图](docs/ROADMAP.md)和固定提交结果为准。

历史Task58工程[交付C](docs/tasks/2026-11-12-performance-delivery-c-task58.md)汇总最终配置、同版本回归、清理与RDMA重启边界；工程收口完成，M2正式资源门仍未通过。

## 服务器与开发环境

| 用途 | R770-1 | R770-2 |
|---|---|---|
| SSH alias / 管理地址 | `r770-1` / `192.168.1.109` | `r770-2` / `192.168.1.102` |
| 角色 | 唯一权威源码、Git、开发和实验目录 | 同提交构建、测试和互传对端 |
| 项目路径 / 用户 | `/home/Su/projects/CPNetFlux` / `Su` | `/home/Su/projects/CPNetFlux` / `Su` |
| 数据网 | `eno17095np0` / `mlx5_0` / `192.168.100.1` | `eno17095np0` / `mlx5_0` / `192.168.100.2` |

两端为 PowerEdge R770、Xeon 6515P、32 逻辑 CPU、约 30 GiB RAM；Ubuntu 26.04.1，g++ 15.2、CMake 4.2.3、Python 3.14.4。环境快照、构建方法与实验边界见 [R770 环境](docs/coordination/ENVIRONMENT.md)；动态值以实机为准。项目使用 C++20/CMake/Linux、POSIX 文件 I/O，可选 io_uring 仅用于文件 I/O。

## 开发与证据

1. 在 R770-1 项目根目录单人串行开发；R770-2 只接收固定提交。Windows `D:\Project\CPNetFlux` 用于连接、查看和应急回收，不另建并行工作区或使用子代理。
2. 修改前记录范围、输入提交、非目标与验收；保留已有无关修改，只提交明确文件并推送已核实 GitHub remote、回读 SHA。
3. 双机互传前核对同提交、构建配置与二进制 SHA-256；数据明确绑定直连接口，TCP 经该网卡不等于原生 verbs。
4. 原始实验保存在 R770-1 `/home/Su/experiments/CPNetFlux`；Git 只保留代码、测试及结果说明，不提交凭据、大 payload 或构建产物。CPSS(DCC) 独立管理。

历史结果按输入提交和环境解释，见[研究基线](docs/RESEARCH_BASELINE.md)；该历史基线不覆盖当前 V3 规则。迁移与旧环境来源见[迁移记录](docs/tasks/2026-10-30-r770-migration.md)。
