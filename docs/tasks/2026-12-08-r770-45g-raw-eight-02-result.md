# R770 八流裸 TCP 46 Gbps 复核结果

第 1 阶段已执行。双向 8 秒样本三次通过，反向另有一次控制连接重传。前向 30 秒再次出现八条控制连接各重传一次，双向零重传基线未通过。V3 发送突发定位和任务级时隙调度候选暂缓。[范围和预登记](2026-12-08-r770-45g-raw-eight-02.md)

## 实测矩阵

双端直连绑定 192.168.100.1/2，eno17095np0 MTU 1500，RX/TX 1024/1024，八个独立 iperf3 进程，1 MiB 窗口请求，256 KiB 每次写入，175 µs 应用 pacing，850 MB/s socket 上限和 1 秒预热。R1 应用核为 0、1、10–15，R2 为 0、2、20、22、24、26、28、30。DATA 分布在 q2–q9，每侧每行回收 8 条 DATA 与 8 条控制连接终态。前向两次短窗均通过后启动前向长窗。反向短窗有拒收，未达到预登记的反向长窗条件。

| 顺序与方向 | 正式窗口 | TCP 有效接收 Gbps | DATA 重传 | 控制重传 | 两端 RX 物理丢弃 / OOB / missed | 判定 |
| --- | ---: | ---: | ---: | ---: | --- | --- |
| 01 R1→R2 | 8 s | 45.997285 | 0 | 0 | 0 / 0 / 0 | 通过 |
| 02 R2→R1 | 8 s | 45.997915 | 0 | 0 | 0 / 0 / 0 | 通过 |
| 03 R2→R1 | 8 s | 45.998611 | 0 | 1 | 0 / 0 / 0 | 拒收 |
| 04 R1→R2 | 8 s | 45.996464 | 0 | 0 | 0 / 0 / 0 | 通过 |
| 05 R1→R2 | 30 s | 45.999836 | 0 | 8 | 0 / 0 / 0 | 拒收 |

8 秒样本的 q2–q9 各收约 449 万包，30 秒样本各收约 1,546 万包。发端 TX 与收端 RX 的网卡 priority 0 字节相符。将 priority 0 接收增量按含 1 秒预热的窗口折算，五行都约 48.24 Gbps，所用字节口径含 NIC 统计开销。按接收端起始时间对齐 iperf3 约 100 ms 记录，将相交区间内的字节按时长分配给共同的完整桶，四次短测的合计估算范围为 45.86 至 46.14 Gbps。长测为 42.30 至 49.92 Gbps。估算依赖区间内速率均匀的假设，且计时来自八个独立进程，无法用于微秒级突发归因。

两端的 priority 丢弃、物理缓冲阈值计数、全局接收 pause、q2–q9 WQE/缓冲分配错误和对应 IRQ 核 softnet dropped/time_squeeze 在本矩阵中均零新增。驱动同为 mlx5_core、内核 7.0.0-44-generic，固件 R1 为 16.35.8002、R2 为 16.30.1004。固件差异是现状记录，原因仍待验证。02 行 R1 主机级 TCP 重传增加 1，实验 DATA 和控制四元组均未出现重传，按原逐连接门判定通过。所有五行的隔离、子进程回收、内存和实验监听清理通过。双端生产 2121 保留，结束后没有直连 established 连接。

## 控制连接与 ingress 定位

03 行唯一事件归属 R2 192.168.100.2:45095 → R1 192.168.100.1:46373 的控制连接，按四元组预测 R1 RSS q3。05 行八个事件都归属 R1 发出的 iperf 控制连接，各增加 1，R2 的 RSS 预测分别覆盖 q8、q13、q19、q35、q42、q52、q53、q57。05 行这八个事件在接收窗口结束附近、约 0.5 ms 内陆续收到 CLOSE 销毁事件。两行首次观测到的非零均在终态，TCP_INFO 的 retrans_total 为 1、bytes_retrans 为 0。收据没有 TCP sequence 或旗标，目前无法区分 FIN 重发、ACK 未达和其他连接收尾时序。历史 forward-fq850 的 45.998 Gbps、30 秒样本同样八条控制各重传一次、八条 DATA 和 NIC 零错误，仍是拒收。

历史 V3 窗口 A/B 的四次前向任务中，R2 的 rx_discards_phy 与 rx_dropped 分别同增 286、851、1196、767，rx_out_of_buffer 和 rx_missed_errors 未增加。此次裸 TCP 在接近约 48.24 Gbps 的网卡统计负载下未复现这组物理丢弃。V3 的物理丢弃与裸 TCP 控制终态事件现在各有独立四元组及计数证据，触发机制还不能归为同一事件。2 MiB 两个反向诊断仍保留旧验证器拒收，未改变门槛。V3 现有合格双向中位数仍是 43.139 和 43.285 Gbps，双向 45 Gbps 尚未验收。[上阶段窗口对照](2026-12-08-r770-45g-network-01.md)

## 下一轮可证伪的网络对照

1. 预登记一次 R1→R2 的 46 Gbps 双臂。两臂保持同一八队列、核心、socket 速率与 30 秒窗口。先执行原 iperf3 单流进程组合。两端仅在独立测试口采集本轮控制四元组的 TCP 包头，按 sequence/ACK 对齐 SYN、FIN、ACK 及重发，让同一四元组在发端出口、对端入口和回向 ACK 都可追踪。使用非混杂抓包，控制数据上限，检查抓包丢失。实际确认两端可读取 tcp_retransmit_skb tracepoint 的字段，tcpdump 可枚举直连接口。
2. 与同 q2–q9、同速率、同 DATA 端口布局的独立低速控制收尾对照。可选择在实验专用的内存 TCP 发载器内延后关闭会话，使 DATA 停止后有固定排空时间，并在新收据中保持 DATA 流及任一控制流零重传。如果原事件只在尾段发生，且两端序列证据给出丢失或重发位置，即可区分工具控制时序和真实链路问题。原两次长测继续按原口径拒收。
3. 同步取 R2 的物理端口、priority 0、queue WQE、softnet、NET_RX 和 IRQ 计数。若物理丢弃随裸 TCP 在持续负载下复现，以同一 offered rate 和进程 CPU 组做一对应用端口映射，把 DATA 从 q2–q9 换到另一组独立 IRQ 队列，保持系统 RSS 配置。错误跟队列走优先查 RSS/IRQ/NAPI 服务，跨队列组一起出现的 priority/物理丢弃优先查本机 NIC ingress 和对应链路端口。若裸 TCP 双向重新满足全部网络门，再用 V3 的逐 lane 入队时间、前一帧 write 重叠、接收时窗及 NIC 计数做因果对照。

## 固定版本和复现

双端以 d21c7a533d61377abbc7c901a05827c262391c84 核对原配置与程序，然后以同运行时、含严格控制 socket 收据的 3e2f05dc99d0c65ff903776c9ab013cb884fcc19 执行。两端 CMake RelWithDebInfo/Ninja 配置一致，构建三个目标通过。相关 SenderPacer、SenderPacing、KernelPacing、ReceiveBuffer、Layered 和 mmap smoke CTest 两端各 38/38。Python 实验测试两端各 51/51，包括缺失控制端点、四元组不配对、一次控制重传与物理丢弃拒收回归。IPv4 TCP 独立复核确认监听和连接状态。旧通用 ss 查询打印过 RTNETLINK 提示，逐连接终态通过 NETLINK_SOCK_DIAG 独立采集，双方各收齐全部 16 条且两端本地探针自检通过。

| 运行程序 | 两端 SHA-256 |
| --- | --- |
| cpnetflux-gridftp-server | e23590a60fe5606bc7ad98274ec4a9843c7ca51bbe242d7ea77223eb9f154809 |
| cpnetflux-tree-download-client | 7f4e3bd14bb5b2bf373815ff67cbf6c5fb1b19def34052e02075b2576b64c3df |
| cpnetflux-tree-upload-client | eb82d080aaad2efa1c204991b316e8bc4ead73586af7de85edd587faea09411b |
| /usr/bin/iperf3 | 41862b6f29d72eef193fe947d0f0451e377ea93374b3fe96b4808c64c7f3d4f6 |

从 R1 项目根执行以下命令。新实验使用独立空目录标识。

~~~bash
python3 -B tools/perf/run_r770_raw_headroom.py \
    3e2f05dc99d0c65ff903776c9ab013cb884fcc19 \
    2026-12-08-r770-45g-network-eight46-abba-02 \
    --eight-46-abba --socket-bps 6800000000
~~~

原始目录为两端 /home/Su/experiments/CPNetFlux/2026-12-08-r770-45g-network-eight46-abba-02。R1 顶层保留 preflight.json、postflight.json 和五行汇总，两端各保留八流 iperf3 JSON、stderr 和各行 receipt.json。历史拒收目录为同根下的 2026-12-08-r770-45g-network-forward-fq850。
