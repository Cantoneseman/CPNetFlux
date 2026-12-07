# R770 私有 tmpfs 冷写验收进度

R2 本机通过三对 5 GiB 冷写，大页候选进入双机准入待测。双机两次观测到其他任务流量，均在创建实验服务前退出。前向 35 Gbps、双向 40 Gbps、8 GiB 稳态和恢复、通用四流 TLS 30 Gbps、星光受管多流仍待验证。

## 冷事务映射

双端原输入 `f35b2fb685d7cd481029d4c3ca8d40ae4a925776`。本机诊断提交 `2b91f854a2d55f68e0277b9056b368e233dc4d6f`。同一 mount namespace 中交错重挂私有 6 GiB tmpfs，每次新建并截断测试 inode。Su 在 CPU 16/18/20/22 运行生产 `MappedFileWindow`，4 worker、64 MiB 映射窗口、256 KiB 写粒度、相同数据和写入跨度，每字节仅写一次。先计时，随后独立 `pread` 校验全部数据，最后 unlink。两臂 mount 至最后冷写完成计入表内墙钟，含 mount、启动、创建目标和实际写入，不含独立校验。worker CPU 累计覆盖四线程各窗口写区间，进程 CPU 是含 buffer 初始化、映射与释放的写阶段，校验另计。

| 对照 | 冷写含准备墙钟 never / within_size | 墙钟节省 | 冷写 worker CPU never / within_size | 写阶段进程 CPU never / within_size |
| --- | ---: | ---: | ---: | ---: |
| A | 921.8 / 551.5 ms | 370.3 ms | 3.335 / 2.105 s | 3.445 / 2.119 s |
| B | 913.4 / 541.1 ms | 372.3 ms | 3.281 / 2.059 s | 3.379 / 2.075 s |
| C | 897.4 / 532.3 ms | 365.1 ms | 3.250 / 2.039 s | 3.358 / 2.054 s |

每次 `never` 为 1,310,720 次 minor faults，`within_size` 为 2,560 次，均零 major faults。两个独立 `smaps` 观测试次核对实际 VMA 地址、文件 offset 和 inode。80 个窗口都满足 PMD 2 MiB 地址/offset 对齐，`ShmemPmdMapped` 下界合计为 0 与 5,368,709,120 字节。两臂使用默认映射，因此没有启用额外对齐。独立观测时的样本不进入计时表。本机从挂载到最后冷写的配对中位节省 370.3 ms，可以进入需要验证约 172 ms 关键路径收益的双机测试。双机任务还有 socket 等待、时间重叠和网络因素，本机节省不能直接换算成实测吞吐。

## 双机窗口与安全验证

双端使用 `e382a1b0f665f5a33770c86ccbc9543dbb3348b3`、`778d8f3589a7b5b7c40fc9636f3eba9d502fe08f` 和 `38eb7510eb3b69052f380fccc068133106694d99` 的固定构建。期间分支收到独立的 opt-in online upload 和目录前导修复提交 `e858566` / `06f4960`，均保留。测试使用默认下载路径。三个运行时二进制 SHA-256 双端相同，按 server、download、upload 顺序为：

```text
f862766de5a1132a9f5ce0e14c6e16d9e6ee725bd850478a45333da6235fb334
ae8d3344882b22c56b513cb3f3a4c1779202288c9eb1605884cac72c1ed45e94
21c4b71f9713aa3d4ed9426791b2e068e7fbf38783cb447ab5649c440a8764b0
```

两次有完整预检收据的空载窗口中，R2 RX 字节分别增加 275,395,911 与 275,594,668，R1 TX 字节增量完全对应。两端在窗口边界均无 established socket，但独立时间戳观测捕获其他任务使用 41621、41800–41803。前置预检也出现外部传输进程和 R2 全机 memory PSI full 增量。通用 TLS 双机预检在 R2 memory PSI full 增量时退出。第二次明文预检曾因空清理列表额外报告 cleanup error，原因是当时尚未创建资源。现已让 postflight 保留实际启动失败原因。只读核对保留原生产 2121、ring 1024/1024 和共享 `/dev/shm`。

R2 本机 512 MiB 四流在普通 tmpfs 通过 token、仅控制 TLS、控制和数据 TLS。再于私有 `never` 和 `within_size` 各验证三个模式，均为四 TCP、256 KiB DATA、每流 1.5 GB/s pacing、请求 1 MiB 接收缓冲并读回 2 MiB、buffered inline mmap、CRC32C 和 16-chunk checkpoint。两个挂载策略下各让 TLS 运行在写完 16 个块后退出，复跑跳过 16 MiB，最终都核对 512 个 checkpoint 及相同外部 SHA-256 `ad2f2f84c6cc1fe087ca4c4ccf19012aa50491eefa1873fcace327c8d33c6d63`。临时目录、挂载和测试服务已清理。第一次私有 2 GiB 部署中的客户端退出记录没有足够细节定位，后续按测试三组文件合计使用 4 GiB 挂载容量。在 4 GiB 首次运行观察到某 lane 无 pacing sleep，因此未延迟创建 timerfd。修复 smoke 的断言，继续验证 spacing、实际 timer arm/read 与正确性。私有恢复双臂通过后，没有得到跨机 TLS 性能样本。

星光受管路径的代码和测试核对定位到 `src/config/tree_transfer_options.cpp` 的 `connections != 1` 限制，站点 CLI `tools/site/cpnetflux_site.py` 默认构建单流。现有控制和数据 mTLS 均校验证书，`SITE_BIND` 将一次性 DATA proof 绑定到拥有站点身份的控制会话，`XDIR` 和发布检查读取站点目录授权。CTest 覆盖站点卡、agent workflow、证书 pin、不同控制会话的 proof 交叉与重放拒绝、目录授权和星光适配器。下一阶段首先验证同一个受管 batch 的四条 lane 都带已授权身份、操作、目录和批次，异身份/目录/方向的 lane 被拒且无法发布，随后验上传、下载、任一 lane 中断恢复与身份撤销。多流前需补批次级授权和所有权不变量并覆盖其回归。

## 复现及现场依赖

本机原始数据在 R2 的 `/home/Su/experiments/CPNetFlux/2026-12-07-r770-cold-thp-admission-01-local`。R2 的同名前缀 `-security-local` 与 `-private-recovery-final` 含 TLS、恢复和挂载证据。R1 的 `2026-12-07-r770-cold-thp-admission-01`、`-retry` 和 `-window` 保留预检收据、双端计数和完整失败原因，`-tls-launch.log` 保存 TLS 预检。

```bash
cmake --build build -j 6
ctest --test-dir build --output-on-failure -R 'cpnetflux_site_|cpnetflux_starlight_adapter|cpnetflux_tls_large_data_comfort_smoke|cpnetflux_mapped_(cost_bench|lifecycle|download_config|download_fault)_smoke|cpnetflux_large_data_receive_buffer_resume_smoke'
python3 -B tools/perf/test_r770_annual_optimized_runner.py

# R2, create an empty Su-owned evidence directory and pass its path.
sudo -n /usr/bin/unshare --mount --propagation private /usr/bin/bash \
  "$PWD/tools/perf/run_r770_cold_thp_local.sh" "$(readlink /proc/self/ns/mnt)" "$evidence"

# R1, after fixed-commit build receipts and a reserved idle window.
CPNETFLUX_COLD_THP_RUN="$run_id" python3 -B tools/perf/run_r770_cold_thp.py run "$commit"
```

双机准入需要预留双方直连链路、实验 CPU 及内存的同一窗口，管理面保持可访问。若当前已有实验，原任务自然结束后再预约。每阶段开始前读取生产 PID/start、显式 bind 与接口路径、空载接口增量、memory/swap 和 socket。固定 q2–q5，核对选中的四元组、实际 RSS 和 IRQ 核，双端 ring 保持 1024。时间口径包含本次私有挂载、目标准备和 client 至退出，独立 SHA 与清理单列。5 GiB 前向两臂都通过完整性、资源和零实验重传、OOB/missed，候选达到 35 Gbps 且优于对照后才跑双向五对。双向候选中位数各达到 40 Gbps 且优于对照，再跑 8 GiB 稳态、尾段和独立的中断恢复用例。TLS 可在独立窗口完成同口径三次每向基线，原始值不得混用本机结果。

若独占窗口也出现队列异常，分别记录目标 RX queue packets、TX completion、missed/OOB、微秒级发送窗口、IRQ/NET_RX 和逐 socket 重传。先固定同一组四元组与 ring 1024 做有编号的短负载对照。只有计数能定位到设备队列，才由现场管理员选一个 RX 变量做基准、候选、恢复后的三臂读回验证。网络设置修改需要单独授权。

100G 专线验收沿用[现场 runbook](../release/R770_FIELD_TRIAL_RUNBOOK.md)。现场先记录线路接口速度、实际 IPv4 路由、RTT、独占窗口和协议开销，测绑定直连的 raw TCP 或所选 verbs 负载上限。各端使用实际目标文件系统、远端授权目录和生产持久化语义，先分别测源持续读取与目的持续写入加提交，采样窗口须覆盖缓存耗尽后的稳态。100 Gbps 对应 12.5 GB/s 的十进制线速，应用有效数据扣除链路、协议和 TLS 开销后以现场 raw 上限作为参照。正式验收报告双向五对、端到端和稳态速率，计时含目标准备与 durable finalize，留存各 lane、存储队列及网络错误计数，校验外部 SHA、撤销和断点恢复。文件须大于可能掩盖存储速率的缓存工作集，并先按现场可用空间和配额定量。当前记录提供 R770 tmpfs 与 TCP 证据，100G 专线和真实存储的结果待现场测试。
