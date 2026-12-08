# R770 八流 TCP 排空与控制半关闭结果

2026-12-08 在 R770-1→R770-2 用本轮用户态发载器复核了 46 Gbps、30 秒的立即半关闭。有效实收 45.999972 Gbps，八条控制连接首个 FIN 均获确认，双方 DATA、控制、网卡和资源门通过。未复现原 iperf3 FIN 重发，预登记的 20 ms B 臂未触发。历史 iperf3 长测仍按八条控制连接各一次 FIN 重传拒收。CPNetFlux 双向 45 Gbps 完整任务仍待验证。[本轮预登记](2026-12-08-r770-45g-drain-close-02.md) · [原 iperf3 定位](2026-12-08-r770-45g-control-close-01-result.md)

## 发载与收尾时序

- 直连 TCP 显式绑定 192.168.100.1/2。八流目标总速率 46 Gbps，每流 5.75 Gbps，预热 1 秒并计量 30 秒。每次写 256 KiB，应用 pacing 粒度 175 µs，每 socket 上限 850,000,000 B/s。两端收发缓冲均请求 1 MiB，内核返回 2 MiB。使用历史进程核组和 DATA 四元组，R2 的 q2–q9 每队列实收 15,446,439–15,447,787 包。两端环为 1024/1024，MTU 为 1500。
- 每条 DATA 连接核对发送、R2 应用接收和 R2 TCP_INFO 接收的总字节，全部相等。有效计量 172,500,451,328 B，连预热共 178,248,744,960 B。收齐八条 DRAINED 后，R1 的八条 DATA TCP_INFO 均为 `unacked=0`、`notsent=0`，随后记录单调钟 t0。末次 DATA 写完到 t0 为 2.622 ms，最后一条 DRAINED 到 t0 为 36.355 µs。
- t0 后发送尾部一字节 `E` 并立即逐条 `shutdown(SHUT_WR)`，八条半关闭发生在 t0 后 24.708–88.250 µs。八条 DATA fd 保持打开直至控制连接结束。各流通知和终态在 `r1-load.json` 和 `r2-load.json` 中。

| 样本 | 运行提交 | 有效实收 Gbps | 末次 DATA 写完至 t0 | 判定 |
| --- | --- | ---: | ---: | --- |
| `smoke-01` | `e2af685` | 4.000172 | 51.753 ms | 八流短测，观测和网络通过 |
| `a-01` | `e2af685` | 45.999830 | 52.460 ms | 观测和网络通过，存在发载器额外等待 |
| `smoke-02` | `187dfcb` | 3.999977 | 3.656 ms | 事件唤醒版八流短测通过 |
| `a-02` | `187dfcb` | 45.999972 | 2.622 ms | 正式复核通过网络门，未复现 FIN 重发 |

首版接收线程等到一次 50 ms `recv` 超时才检查最终发送计数，足以掩盖要测的收尾现象。保留原收据后，改为每流用本机通知 fd 唤醒，重跑 loopback 与短测，再用独立 `a-02` 复核。自建发载器使用专用控制四元组、DRAINED 消息和自己的连接生命周期。2.622 ms 包含用户态通知与双方确认。这个单次结果只回答该发载器在确认 DATA 排空后立即半关闭的表现，原 iperf3 发出首个 FIN 时的 DATA 排空状态仍未知。

## 包级和网络门

- cBPF 仅纳入八对控制四元组，双向控制源端口 28000–28007 对应 46370–46377。用含控制、DATA、其他 IP 的 48 个合成输入验证，只有预期的 16 个控制方向包命中。双端接口软件时间戳，snaplen 54 B，抓包缓冲请求 2048 KiB，每端最多 512 包。`a-02` 双端各 104 包且 capture drop 为零，四元组、序列、ACK、flags、窗口和负载长度多重集一致，DATA 命中零。
- 八条 FIN 两端各看到一次并获得确认。R1 本机从发出 FIN 到收到首个对应 ACK 为 103.884–114.513 µs，R2 本机从收到 FIN 到发出 ACK 为 28.186–98.196 µs。延迟来自各自主机时钟，双端用四元组和序列号对齐。
- 每端有八条 DATA 和八条控制 NETLINK_SOCK_DIAG 终态，TCP_INFO `retrans_total`、`bytes_retrans` 全零，`Tcp.RetransSegs` 零增量。限定同一组控制四元组的 `tcp_retransmit_skb` 无事件，trace stderr 为空，trace/抓包/发载进程均退出 0。双端物理丢弃、OOB、missed、softnet dropped、其他原网卡错误及 swapout 均零增量。
- 预检和事后网卡及服务标识一致。两端均保有生产 2121 listener。事后用 IPv4 `ss` 和进程检查确认，直连无 established 实验连接，发载及观测进程均清理。发载使用内存，两端保留日志、包头和收据。

## 版本和复现

输入为 `9be979d5549f4471778e06ba3f9339540701f69f`。首轮固定 `e2af6853d4f52b00e93b054dfb6f7ad6ebc28793`，正式复核固定 `187dfcbbdac91661778d9ec6e4474eefd27a1251`。两版分别推送并读取远端 SHA，同步 R2 后按同配置构建再发载。正式版本两端 CTest 各 38/38，Python 各 55/55，包含 loopback 的 DRAINED 字节、t0、0/20 ms 半关闭、超时回收及事件唤醒。首版测试曾误用 socketpair 返回的 tuple 作上下文，事件唤醒测试曾在 AF_UNIX 上尝试读取 TCP_INFO。修正测试对象后通过，现场只运行通过门禁的版本。

两端配置为 Ninja、RelWithDebInfo、`/usr/bin/c++`、0.1.0，TLS/RDMA/ISAL/IOU 及测试开启，桌面和跨域关闭。两端文件 SHA-256 一致。

| 文件 | SHA-256 |
| --- | --- |
| `cpnetflux-gridftp-server` | `e23590a60fe5606bc7ad98274ec4a9843c7ca51bbe242d7ea77223eb9f154809` |
| `cpnetflux-tree-download-client` | `7f4e3bd14bb5b2bf373815ff67cbf6c5fb1b19def34052e02075b2576b64c3df` |
| `cpnetflux-tree-upload-client` | `eb82d080aaad2efa1c204991b316e8bc4ead73586af7de85edd587faea09411b` |
| `run_r770_drain_close.py` | `f8fed146311e9f2844236a1b5e85e64813018f604d4fcf3d3f80edd8a8ea0fd9` |
| `r770_drain_load.py` | `1862c2f6c1be240ebc4de1bc3a5b7b59c28ff594d4860c5d1fc7643bf6fdd8bc` |
| 前轮 `observe.py` | `f464b3b41a96d69124465b8559afb5839c8b7d384898e62a83ff0b0ed0f3c479` |

以下是在 `/home/Su/projects/CPNetFlux` 执行的门禁和本轮完整发载命令。该 runner 的正式 A 依赖固定提交的 `smoke-02` 合格收据和空闲预检。原 `smoke-02`、`a-02` 目录保留。若另外复跑同版本 A，沿用已有预检收据并为正式样本指定新的后缀。

```sh
cmake --build build --parallel 4 --target cpnetflux-gridftp-server cpnetflux-tree-download-client cpnetflux-tree-upload-client
ctest --test-dir build --output-on-failure -R 'SenderPacer|SenderPacing|KernelPacing|ReceiveBuffer|Layered|cpnetflux_mapped_.*smoke'
python3 -B -m unittest discover -s tools/perf -p 'test_*.py'
rev=187dfcbbdac91661778d9ec6e4474eefd27a1251
python3 -B tools/perf/run_r770_drain_close.py smoke smoke-02 "$rev"
python3 -B tools/perf/run_r770_drain_close.py a a-02 "$rev"
```

四次实验分别位于两端 `/home/Su/experiments/CPNetFlux/2026-12-08-r770-45g-drain-close-{smoke-01,a-01,smoke-02,a-02}`。R1 的 `a-02/result.json` 含完整判定、逐流时序和包序。`preflight.json`、`postflight.json`、`case.json` 与 `idle-r*.json` 含版本、配置和隔离证据，`exact-filter.json` 及 `bpf-proof*.{pcap,json}` 含过滤验证，`observations` 含双方抓包与 trace 完整命令。物理文件分别为 R1 `a-02/r1-capture/control.pcap` 和 R2 `a-02/r2-capture/control.pcap`，同目录保留抓包 stderr 和 trace。两份 PCAP SHA-256 为 `7494501e397e8c3b17a64995055f901da094cb8be08692dee1813b564bbc78c6` 与 `bfa1113672164c7d89ff2c6a6acea4d289319f09e36f41514860936143c26a47`。

## 下一项最小实验

回到原 iperf3 八流 46 Gbps/30 秒，保留当前控制包头与 SOCK_DIAG 采集，先用一次短测验证 R2 的内核观测。仅跟踪该次八条已匹配的控制连接，记录原始 FIN 从 `tcp_v4_rcv` 到 `tcp_v4_do_rcv`、`tcp_rcv_state_process` 或 `tcp_fin` 的本机时间戳及相应序列号，再与 `tcp_send_ack`、`tcp_delack_timer` 和 ACK 出接口的时间关联。上述候选挂点已在 R2 枚举到，参数解析和关联精度待短测验证。若首个 FIN 在协议栈入口后迟迟未处理，另采样同 socket 的 backlog 入队和处理点，区分排队与 socket 被占用。若 FIN 及时处理但 ACK 出口延迟，则用同 socket 的 ACK 定时/发送证据缩小范围。限定四元组和有界事件量，记录观测的丢失数。用每端本地时间配合同序列及 ACK，保留原零重传和网卡门。双向裸 TCP 均通过原门后再进入 V3 短窗口诊断。
