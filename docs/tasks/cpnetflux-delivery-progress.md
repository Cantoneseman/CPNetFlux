# CPNetFlux 交付进度

## 阶段 3.6.10 / 保持发送反馈并验证双节点恢复

3.6.9 两端各 367 项通过。24 次零物理丢弃。R1 自动 79.70，单批通过。R2 69.70 Gbps，波动和相对性能未通过。下一版只缩短双节点低压力恢复周期。

3.6.8 两端各 367 项通过。八次初筛均无物理丢弃和缓冲耗尽，R1 自动仅 59.79、R2 自动 69.35 Gbps。不能凭与退化基准的比例收口。

3.6.7 两端 367 项通过。自动 R1 85.15、R2 68.90 Gbps，仍各一次物理丢弃。验证短往返专用连接的发送内存预算。

3.6.6 两端 367 项通过，24 次 SHA 一致。R1 自动 85.88 Gbps、丢弃 33，性能 86.08 Gbps、丢弃 0。R2 自动 60.19 Gbps、丢弃 170，性能 57.41 Gbps、丢弃 361。下一轮限制应用未发积压，保留原有风险判据。

3.6.5 两端 366 项通过，24 次 SHA 一致。R1 / R2 自动 84.35 / 66.40 Gbps，各 1/4 出现物理丢弃。接收调节单独不足，接下来控制每次 TCP 提交粒度。

3.6.4 两端 365 项通过，8 次分时诊断均无物理丢弃。R1 自动 85.43，R2 58.46 Gbps。R2 发现积压时小幅 OOB 长期压制恢复，下一步只改双节点自动组。

[任务与下一轮](tcp-adaptive.md) · [设计](../DECISIONS/tcp-adaptive-default.md) · [全部结果与复算](../experiments/tcp-adaptive/README.md)。保留高性能条件默认。阶段 4 暂缓，历史交付入口失效。

- 代码 `872550688`、`eb74e9da8`、`7da27871cfefafe3de94418de502fb57811a05e5` 已推送回读。最后一版每端 363 项定向测试通过。15 个批次，112 次全文件和 2 次恢复独立 SHA 一致。双机及回环边界见报告。
- 最新[首批](../experiments/tcp-adaptive/queue/gates.csv)和[独立复测](../experiments/tcp-adaptive/confirm/gates.csv)自动中位 Gbps 为 R1 86.28 / 85.47，R2 53.48 / 72.21。各 8/8 胜兼容。R1 复测参照有效，速度比例 100.91%，但自动出现 38 次物理丢弃。R2 两批累计 533 次物理丢弃，缺健康参照。稳定性均未验收。没有证明未经调优的新装环境或持续 100 Gbps。
- 下一轮优先将 R1 启动并发与恢复过程分开验证。R2 独立查许可升至 6 前后的丢弃和回退后消费不足。R2 保持本轮实测提交。不得撤回全部优化收口或进入阶段 4。

## 历史阶段 3.5 / 保留原有条件默认，交付安排已由 3.6 覆盖

- **输入与决策**　阶段 2 交接 `28d2ab396`、研究候选 `6551f86fa`。已完成 3.1～3.5。[开关处置](../experiments/tcp-default/switches.md)与[验收标准及实施记录](tcp-default.md)。`61b3efc06`、`7d555311f` 两版在真实自动入口共完成 48 次同版对照。R2 自动组累计 11,894 次物理丢弃。R1 保护版四次压力回退，仅增 6.36%，CPU 为同批显式组的 171.92%。两组均不推广，显式复现保留。
- **唯一交付输入**　`9c102b50c9dbf4f63862ce4b3f4f22fee38d723c`。三次代码提交均已推送并回读。双机同提交、[同配置](../experiments/tcp-default/build/9c102b50c.id)、[程序与基准 SHA](../experiments/tcp-default/build/9c102b50c.sha256)，[每端 356 项定向测试通过](../experiments/tcp-default/build/9c102b50c.tests)。交付输入保留旧 V3 选择与检查点，增加接收摘要与兼容入口。归档提交仅补充证据和记录。
- **验收结果**　[实际标准命令与结果](../experiments/tcp-default/README.md)。新文件 25 GB、8 路、明文 TCP、普通 tmpfs、CRC32C，双端无实验变量。[双向各四轮](../experiments/tcp-default/final/trials.csv)完整通过 SHA-256，中位 R1 收 58.84、R2 收 24.04 Gbps。另见[诊断](../experiments/tcp-default/final-misc/summary.csv)、[双向中断恢复](../experiments/tcp-default/final-misc/recovery.csv)、[注入失败](../experiments/tcp-default/build/final-frame.jsonl)和[复算命令](../experiments/tcp-default/reproduce.md)。共 49 份 CSV 复算一致。
- **边界**　现场可能有历史调优，接收吞吐仍未达到线速。评估组一次受控低空间触发个人配额失败，另有一次诊断在 SHA 前中断，均单列排除。真实磁盘和 TLS 仅验功能。原始数据与构建保留在两机实验目录，不入库。没有开始打包、干净安装或专网验收。
- **下轮唯一入口**　阶段 3 无遗留阻塞。仅当用户指定阶段 4 时，从 4.1 固定交付范围开始，核对目标系统、架构、依赖、组件与桌面能力声明同构建清单一致。禁止使用两版研究提交或显式实验环境替代交付输入。

## 阶段 2 / 2.4 / 历史交接，研究候选已冻结

- **最近完成**　基于[阶段 1](../experiments/tcp-partition/STAGE1.md)的 `01b9dda76` 完成 2.1～2.4。冻结 `6551f86fa8306c486fb7a7e55f54dd972c691aeb`，GitHub 原分支已回读。见[配置矩阵、限制与退出条件](../experiments/tcp-freeze/README.md)和[任务记录](tcp-freeze.md)。未更改默认策略。
- **验收**　[同配置](../experiments/tcp-freeze/build/6551f86fa.id)、[同程序摘要](../experiments/tcp-freeze/build/6551f86fa.sha256)、[每端 355 项通过](../experiments/tcp-freeze/build/6551f86fa.tests)。[正式 40 次](../experiments/tcp-freeze/formal/trials.csv)和[同版分时诊断 10 次](../experiments/tcp-freeze/diagnostic/summary.csv)均通过独立 SHA-256。[三次双机中断后无实验变量恢复](../experiments/tcp-freeze/restart/interruptions.csv)均精确跳过已校验字节并发布。按[命令](../experiments/tcp-freeze/reproduce.md)复算 109 份 CSV 一致。
- **限制采用**　25 GB 新文件、8 路 V3 明文 TCP、CRC32C、普通 tmpfs，自然大页供应充足。以接收端计，首批 / 独立确认中位 Gbps 为 R1 自动 57.06 / 56.80，service 87.36 / 87.37，R2 自动 24.10 / 23.04，stripe 67.07 / 69.27。冻结 service 和 stripe，各自对自动组 8/8 胜。两者仍有收包压力和重传风险，仅作为条件默认化评估输入。
- **停止推广**　[收包位置提示](../experiments/tcp-freeze/consumption.md)在 R2 两批为 79.61 / 79.51，对 stripe [7/8 胜](../experiments/tcp-freeze/formal/effects.csv)，但物理丢弃分别增加 1,891 / 105，保留为实验。[普通页分组与组合](../experiments/tcp-freeze/ordinary.md)、[ACK 调序](../experiments/tcp-freeze/pressure.md)均不选用。未证明真实低内存、未调优新装环境、磁盘、TLS 或连续 90 Gbps。
- **备份边界**　代码、构建标识、脚本与精简结果纳入 Git。归档版本用 `git log -1 -- docs/tasks/cpnetflux-delivery-progress.md` 查询。原始日志、JSON、perf 和构建留在实验机。R2 停在实测提交。下次互传前重新核对两端提交和构建。
- **唯一下一项**　阶段 2 已满足研究退出条件。等待用户明确指定 **3.1 两端入口盘点**。验收为列清两端开关、触发条件、依赖冲突和大小边界，逐项标明处置与兼容要求。阶段 3 尚未启动。

## 阶段 1 / 1.4 / 历史交接（已完成）

### 交接依据

|项目|记录|
|---|---|
|本轮问题和范围|已有瓶颈研究能否交接。仅新增本索引及收口报告。未重跑传输、改变默认配置或调整系统，未冻结产品候选。|
|输入与备份|[原任务](tcp-partition.md) 的归档 `80f9747b394bd945063929f1cb2ba4420b784236` 已从 GitHub `origin/codex/V3-GRIDFTP-OPTIMIZED-RERUN-01` 回读。最近代码为其父提交 `9d243cfdaad71cc06986335c689c10c0d9d554a4`。本索引的提交可用 `git log -1 -- docs/tasks/cpnetflux-delivery-progress.md` 查证。|
|构建和测试|两端 RelWithDebInfo，配置 SHA-256 `098076dbae60d3d4d5f71566f1cc7eafbfdb16b95aa59c4607d0626bdedab93e`。[诊断 8cbab2514](../experiments/tcp-partition/budget/8cbab2514.id)、[双向 e21bf65e6](../experiments/tcp-partition/blend/e21bf65e6.id)、[R2 补测 9d243cfda](../experiments/tcp-partition/reserve/9d243cfda.id) 的历史定向 CTest 每端分别通过 343/343、347/347、348/348。|
|本轮离线验收|按[复核命令](../experiments/tcp-partition/README.md)执行布局审计、`audit_tcp.py`、`copy_cost.py`、`compare.py`。104 条记录的历史字段全部吻合，含 64 条正式样本，已核实独立 SHA-256 记录。汇总、配对、链路、时间段、布局和复制统计均一致。另有 [R1 本地恢复](../experiments/tcp-partition/blend/resume.json)。|
|限制采用|25 GB 新文件、8 路 V3 明文 TCP、普通 tmpfs、CRC32C。以接收端计，[同批正式组](../experiments/tcp-partition/blend/paired_summary.csv)原候选 R1 87.95、R2 76.93 Gbps，带低频计数的 auto 57.48、23.80。保留原实验候选作对照。高覆盖条件、R2 波动和 R1 收包压力限制外推。|
|否决与证据不足|否决拆分后完整合并。固定限并发、短读、混合和交付调序未得到稳定综合收益。[节点余量保护](../experiments/tcp-partition/reserve/paired_summary.csv)缓解偏斜，仍落后原条带。复制、NUMA、普通页及收包因果分别归入 2.1～2.3，独立确认留给 2.4。|
|备份边界|脚本、精简统计与文档纳入 Git。本轮未将原始 JSON、性能采样、测试日志和复算输出入库，保留于实验机 `/home/Su/experiments/CPNetFlux/2026-12-17-receive-locality`。未证明持续 100 Gbps、默认安装性能或全模式双机断链恢复。|
