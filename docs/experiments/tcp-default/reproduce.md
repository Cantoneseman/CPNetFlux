# 阶段 3 · 复核与回滚入口

在 R770-1 主项目根操作。阶段记录保存在 `/home/Su/experiments/CPNetFlux/2026-12-17-receive-locality`。`artifacts/rx-<批次>` 有同名源、运行、网络快照、双端资源和校验 JSON，`freeze/<短提交>` 有配置、构建、CTest 和程序哈希，`freeze/<批次>.log` 有运行顺序和清理结论。仓库只存脚本和精简证据。完整提交、构建参数、二进制摘要及两端测试见 [build](build)。代码提交均推送并回读 GitHub 同一分支，归档提交可用 `git log -1 -- docs/tasks/cpnetflux-delivery-progress.md` 查。

## 复算现有原始记录

使用最终归档提交内的脚本，Python 不加 -O。先新建输出目录，避免污染已归档数据。逐条校验执行参数、环境、清单策略、路由、端点、字节和源目标摘要。按接收端、轮号配对，同时检查顺序反转。诊断与中断恢复独立输出。

```bash
set -eo pipefail
J=docs/experiments/tcp-default
A=/home/Su/experiments/CPNetFlux/2026-12-17-receive-locality/artifacts
out=$(mktemp -d)
audit_stage3() {
    local part=$1
    shift
    python3 -B "$J/verify.py" "$A" "$out/$part" "$@"
    diff -qr "$J/$part" "$out/$part"
}
audit_stage3 screen 61b3efc06 bare-default-main1 bare-default-main2
audit_stage3 guard 7d555311f bare-default-guard1 bare-default-guard2
audit_stage3 guard-misc 7d555311f diag-default-guard1 recover-default-guard1
audit_stage3 final 9c102b50c bare-default-final1 bare-default-final2
audit_stage3 final-misc 9c102b50c diag-default-final1 diag-default-final2 recover-default-final1 recover-default-final2
```

## 同版重测

以下为原批次参数。复跑要使用新的独立名称，保留 `bare-default-`、`diag-default-`、`recover-default-` 前缀。原目录和日志存在时执行器会拒绝覆盖。仅可在空闲且空间、用户配额充足时串行执行。旧版本只供研究复现，生产输入只取保守版。不混用两个提交，不用旧评估版覆盖运行中的服务。

在每台机器的同一明确干净代码提交上依次执行 `CPNETFLUX_RX_ARTIFACTS="$A" bash docs/experiments/tcp-freeze/build.sh "$(git rev-parse HEAD)"`。此脚本要求本机现有的相同配置与依赖，且目标归档目录为空。已有构建应先核对对应 .id 和 binaries，不覆盖。批次入口再核对两端身份、基准、BACS、空间、路由及空闲。每轮创建新目标，重启发送端，将进程环境限制为 PATH、HOME、LC_ALL 和分组明确规定的变量。发送端与接收端开关逐次见 runtime.csv。显式候选只在实验组设置。

```bash
Y=docs/experiments/tcp-freeze
# 61b3efc06
bash "$Y/batch.sh" bare-default-main1 reverse 3201 gb25:4:compat,packedsmarttaper,auto \
  bare-default-main2 forward 3202 gb25:4:compat,packedoverlap6stripetaper,auto
# 7d555311f
bash "$Y/batch.sh" bare-default-guard1 reverse 3301 gb25:4:compat,packedsmarttaper,auto \
  bare-default-guard2 forward 3302 gb25:4:compat,packedoverlap6stripetaper,auto
bash "$Y/batch.sh" diag-default-guard1 reverse 3311 gb25:1:auto
bash "$Y/batch.sh" recover-default-guard1 reverse 3313 gb25:1:auto
# 9c102b50c
bash "$Y/batch.sh" bare-default-final1 reverse 3401 gb25:4:auto \
  bare-default-final2 forward 3402 gb25:4:auto \
  diag-default-final1 reverse 3411 gb25:1:auto diag-default-final2 forward 3412 gb25:1:auto \
  recover-default-final1 reverse 3421 gb25:1:auto recover-default-final2 forward 3422 gb25:1:auto
```

本机兼容性与受控故障在最终代码上单独执行。两端轮流跑前两条测试。最后一条使用归档中的测试脚本，在 R1 用相同构建的测试库，禁止把注入变量带入其他进程。

```bash
bin="$A/9c102b50c/bin"
python3 -B "$J/compat.py" "$bin"
python3 -B "$J/compat.py" "$bin" boundary
python3 -B "$J/frame_failure.py" "$bin" build/libcpnetflux_mapped_download_fault_shim.so
```
