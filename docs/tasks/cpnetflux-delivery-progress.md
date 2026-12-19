# CPNetFlux 交付进度

## 阶段 3 / 3.5 / 保守默认版本验收中

输入 28d2ab396 与 6551f86fa。[任务边界与预先验收标准](tcp-default.md)。已完成[开关处置](../experiments/tcp-default/switches.md)。已实现按通道协商与一次性回退。新增三项定向单测通过。61b3efc06 每端 358 项和双机 24 次完整性通过。双节点物理丢弃 11894，撤回。7d555311f 两端 359 项和 24 次 SHA 通过，单节点压力退出后净增 6.36%，CPU 超门槛，不采用。下一项只核验保守版与交接。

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
