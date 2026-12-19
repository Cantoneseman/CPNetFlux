# CPNetFlux 交付进度

## 3.7 进行中，阶段 4 暂停

按用户新指令优先解决正常单文件下载的大小、资源和入口限制。以 d15c3550c 为回滚点，旧的 4.1 入口暂停。见 docs/tasks/tcp-general.md。

## 阶段 3 已收口 / 3.6.10 通过条件默认验收

- 冻结代码 `d15c3550c3ef798b62440158e55cd40034333029`，已推送并回读。R2 保持此代码提交。当前归档提交仅补证据与文档。两端各 368/368 项定向 CTest，通过配置和程序 SHA-256 比对。当前提交取代 3.5 的保守交付输入。
- [正式](../experiments/tcp-adaptive/finish/formal/gates.csv)及[独立复测](../experiments/tcp-adaptive/finish/replica/gates.csv)四项判定均通过。25 GB 八路明文 V3 TCP、普通 tmpfs，自动无策略参数及实验变量。自动整文件中位 Gbps 为 R1 78.79 / 79.65，R2 75.18 / 76.55，达到同批 performance 的 97.69%～105.08%。全部 16 对均快于兼容。所有 48 次正式和 12 次低供应传输无物理丢弃、SHA 一致，两次恢复和 17 项回环检查通过。
- [完整报告与复算](../experiments/tcp-adaptive/finish/README.md) · [逐轮任务](tcp-adaptive.md) · [架构](../DECISIONS/tcp-adaptive-default.md)。仍有小量 TCP 重传及 R1 缓冲耗尽。R1 绝对速度低于历史约 85 Gbps 的候选。低供应验证回退，不保证同样的吞吐。系统现场可能有历史调优，未证明新装同速或持续跑满 100GbE。
- 唯一下一项为用户明确启动后的 4.1 工程交付范围核对。阶段 3 范围内无阻塞，未进入阶段 4，尚未验证独立安装或生产就绪。复测使用明确冻结版本或重新完成两端同提交同配置同程序校验，不能直接混用归档与实测代码的版本标识。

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

### 3.7.1 首批实际命令验证

4815c077d07cbfc73fa0bd0b4b9bc1f3b08fb8a8 已推送并回读。同版 378/378 各两端。bare-default-general-p0a 24 次独立 SHA 全部一致，接收物理丢弃为零。8 GiB、16 GiB、25 GB 单次 auto，接收 R1 82.30、81.58、78.83，R2 63.37、71.68、76.81 Gbps。显式同值参数和普通命令均协商并执行，尚不代表多轮稳定性。

### 3.7.2 入口与容量边界

da9d6c01d 运行时，ebf4d8ba8 修正并复验队列测试，双端各 390 项过门。edge 先过 24 次，含 16 GiB 加 1 字节实测；25 GiB 在 R2 碰到用户配额，另一次重现证实 EDQUOT。原计划 28 GiB 加尾字节随即停止，改用 20 GiB 加尾字节。拒绝样本与成功样本分开归档，见 docs/experiments/tcp-general/edge。
