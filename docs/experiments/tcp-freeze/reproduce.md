# 阶段 2 复核与复现实验

## 复核既有证据

在 R770-1 的 `/home/Su/projects/CPNetFlux` 根目录执行。需要 R1 原始批次、R2 保留的 perf 文件和两个节点的构建指纹。`verify.sh` 创建独立的复算输出目录，读取原始证据，不启动传输、编译、变更设置或清理原有文件。用 `-B` 避免生成 Python 缓存，保留断言，不使用 `-O`。脚本查看已有采样时沿用试验机只读 `perf script` 调用。

```bash
Y=docs/experiments/tcp-freeze
bash "$Y/verify.sh"
```

- [运行器](../receive-sustain/run.py) 保存源 SHA、每次客户端运行数据、独立目标摘要、两机网络起止快照、链路计数、内存和逐连接销毁事件。在 `artifacts/rx-<批次>` 中，`start.json` 与 `end.json` 只比较选定的配置项，`clean1.json`、`clean2.json` 检查本次 tmpfs 目录回收。`order-gb25-<发送端>-<轮号>.json` 给出当轮顺序，`gb25-<发送端>-<轮号>-<模式>.json` 给出每次原始记录，轮号从 0 开始。R1 汇总两机结果，R2 保留本端接收摘要。
- [通用核验](../tcp-partition/audit_tcp.py) 检查双向版本、快照、绑定、通道、连接事件、校验、字节、计时、覆盖、回退、OOM 和顺序。`trials.csv` 中 `payload` 是源与目标一致的文件摘要，`sha256` 是原始记录摘要，`file` 是其文件名。`links.csv` 每次每端一行，`flows.csv` 每次每通道一行。`r*_n*_pre/post_2m` 是 Normal 区 order ≥9 按 4 KiB 页换算的空闲 2 MiB 单元数，不保证分配成功。`r*_node*_pre/post_*` 取自节点 meminfo，单位 KiB。
- [验收核验](accept.py) 逐次比对服务端与客户端实验变量白名单、启动参数、真实分段数、各分段的字节长度、实际交接字节和检查点参数。自动组未开 `RX_COUNTS`，大页尝试、普通页等字段留空。`runtime.csv` 是实际启动与命中记录。`differences.csv` 是同批、同方向、同轮、试验减参照，`effects.csv` 取四对差的中位数。相对差为每对各自除以参照吞吐。`paired_summary.csv` 沿用历史脚本，参照固定为原候选，正负号可能与以 auto 为参照的表相反。
- 定位单列 `intervals.csv`、`windows.csv`、`lanes.csv` 和 `tail.csv`，分别记录时间段、阶段、通道及收尾。50 ms 细粒度记录由原始 JSON 复算，不向 Git 提交全量轨迹。`hints.csv` 是逐租约的低频决策计数，`moves` 统计主动移交，`failed` 统计移交后位置不符，`busy` 为没有空闲目标槽，`chosen` 不是所有载荷帧的命中比例。
- [恢复检查](recovery.py) 对本测试新建的下载客户端发 SIGTERM。实际命令和新旧路径分别见 `interrupted-*.json` 和同名无前缀结果。检查点的 SHA 和最终清单 SHA 仅表示记录身份。完整文件校验另看 `src_hash` 与 `dst_hash`。断电耐久性未测。

## 实验环境与固定版本

仅需复核时不要重建、回退分支或重跑传输。以下用于在授权且无其他写入者的场次复现。以批次对应的明确提交在 R1 构建，R2 只同步相同提交再构建。旧数据目录保持只读。`build.sh` 会拒绝已有快照路径，`batch.sh` 会拒绝同名日志。`batch.sh` 固定了现有实验目录。现场复测须在双端相同提交、构建及基准指纹全部通过后复用该版快照，只给批次增加唯一后缀。另选实验根时，在项目外的运行器副本中改 `D`，保持 `artifacts` 和 `freeze` 相邻。使用下列路径时需先确认路径与现场计划匹配。历史早期提交尚无全部审计脚本，使用归档版本的外部脚本，受测代码对应下文各批次的提交。构建缓存使用 [冻结配置](build/6551f86fa.id) 的 Ninja、RelWithDebInfo 及依赖组合，不能只比较可执行文件名。

```bash
cd /home/Su/projects/CPNetFlux
U=$PWD
D=/home/Su/experiments/CPNetFlux/2026-12-17-receive-locality
A=$D/artifacts
E=$D/freeze
Y=docs/experiments/tcp-freeze
P=docs/experiments/receive-sustain
Z=docs/experiments/tcp-partition
rev=$(git rev-parse HEAD)
V=$(git rev-parse --short=9 HEAD)
export CPNETFLUX_RX_ARTIFACTS="$A" CPNETFLUX_RX_VERSION="$V"
# R1 固定明确提交并构建。R2 只同步该提交，再执行同一条构建命令。仅在建立新快照时使用。
bash "$Y/build.sh" "$rev"
# 在 R1 核对对端提交、编译指纹、主程序、服务端、下载程序、基准工具和空闲前提
source "$Y/preflight.sh"
```

`V` 取对应提交的前 9 位。R1 受控开发，R2 在实测时只接收该提交。归档完成后的文档提交不改变候选版本。对于早期版本，预检和运行器的路径按该提交可用入口选择。

[构建和定向 CTest](build.sh) · [双机预检](preflight.sh) · [批次控制](batch.sh)。互传前执行 `git diff --quiet HEAD`，检查 BACS、内存与空间、直连链路连续 5 秒安静，逐次重新检查 BACS 与链路空闲。服务启动与源文件生成在计时外，所有接收准备都包含在客户端下载时间内。服务端逐次重启以隔离环境变量。接收端目录每次独立新建。实验后检查 `network identical True`、源目标摘要和进程退出。原始数据、构建和性能采样保留在试验机。

## 实测批次命令

以下是原批次参数标识，按版本分列，不在同一版本混跑。每一行 `bash "$Y/batch.sh"` 对应一个或两个顺序执行的独立批次。`forward` 为 R1 发、R2 收，`reverse` 为 R2 发、R1 收。发送端和接收端由运行器绑定直连 IPv4。`gb25:N:...` 为每种模式运行 N 次。`sync` 是约 80% 的软件切点，`group` 和 `ingress` 仅为实验组。`diag`、`imc`、`perfcycles` 和 `recover` 均不参与正式吞吐结论。正式组第一批和第二批对照采用不同随机种子，各组每两轮将顺序完全逆转。独立确认重建同内容的源并重启服务，不能据此推断其他机器或其他日期表现。

```bash
# 6c8a4a76a 和 fc57e070d 在各自正式采样前分别测 R2 空闲计数，输出路径不可复用
(set -o noclobber
 ssh r770-2 "cd $U && python3 -B -" < "$Y/idle.py" > "$E/$V/idle2.json")

# 6c8a4a76a
bash "$Y/batch.sh" imc-grid2 forward 910 gb25:2:packedoverlap6stripetaper,syncpackedoverlap6stripetaper
CPNETFLUX_RX_DIRECTION=forward python3 -Bu "$Z/copy_run.py" "$E" grid-targets stripemap stripefolio mm mm stripefolio stripemap </dev/null

# fc57e070d
bash "$Y/batch.sh" imc-grid-ingress2 forward 920 gb25:2:packedoverlap6stripetaper,ingresspackedoverlap6stripetaper
bash "$Y/batch.sh" bare-freeze-ingress2 forward 921 gb25:4:packedoverlap6stripetaper,ingresspackedoverlap6stripetaper

# 1c3811b7f
bash "$Y/batch.sh" diag-freeze-cut2 forward 932 gb25:4:syncpackedoverlap6stripetaper,groupsyncpackedoverlap6stripetaper,ingresssyncpackedoverlap6stripetaper,ingressgroupsyncpackedoverlap6stripetaper
bash "$Y/batch.sh" diag-freeze-natural2 forward 933 gb25:2:packedoverlap6stripetaper,grouppackedoverlap6stripetaper,ingresspackedoverlap6stripetaper,ingressgrouppackedoverlap6stripetaper
bash "$Y/batch.sh" perfcycles-budget-freeze2 forward 934 gb25:2:syncpackedoverlap6stripetaper,groupsyncpackedoverlap6stripetaper

# ec51ba02d
bash "$Y/batch.sh" diag-freeze-service1 reverse 941 gb25:4:packedsmarttaper,syncpackedsmarttaper
bash "$Y/batch.sh" diag-freeze-confirm1 reverse 949 gb25:4:packedsmarttaper

# 6551f86fa
bash "$Y/batch.sh" recover-freeze-1 reverse 971 gb25:1:packedsmarttaper recover-freeze-2 forward 972 gb25:1:packedoverlap6stripetaper,ingresspackedoverlap6stripetaper
bash "$Y/batch.sh" bare-freeze-main1 reverse 951 gb25:4:auto,packedsmarttaper bare-freeze-main2 forward 952 gb25:4:auto,packedoverlap6stripetaper,ingresspackedoverlap6stripetaper
bash "$Y/batch.sh" bare-freeze-repeat2 forward 965 gb25:4:auto,packedoverlap6stripetaper,ingresspackedoverlap6stripetaper bare-freeze-repeat1 reverse 964 gb25:4:auto,packedsmarttaper
bash "$Y/batch.sh" diag-freeze-final1 reverse 968 gb25:2:auto,packedsmarttaper diag-freeze-final2 forward 967 gb25:2:auto,packedoverlap6stripetaper,ingresspackedoverlap6stripetaper
```
