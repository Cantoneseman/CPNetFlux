# CPNetFlux 交付进度

## 阶段 2 / 2.4 / 待复测

- 当前问题为双向正式与独立复测、恢复验证、候选冻结，见[阶段 2 任务](tcp-freeze.md)。
- 2.3 已完成[压力与现场决策核查](../experiments/tcp-freeze/pressure.md)，`ec51ba02d` 远端已回读。保持原 service。2.2 [分组与组合](../experiments/tcp-freeze/ordinary.md)不推入候选。2.1 [按连接选线程](../experiments/tcp-freeze/consumption.md)保留为复测项。
- 唯一下一项为 2.4 复测和冻结。尚未达到切换阶段的条件。无已知阻塞，复核 BACS、链路与构建后启动。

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
