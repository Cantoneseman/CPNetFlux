# R770 八流裸 TCP 控制连接 FIN 重传定位

前向八流 30 秒样本实收 45.999802 Gbps。R1 的八条 iperf3 控制连接各重发一次零载荷 FIN。两边抓包都看到原始 FIN 与同序列号的重发，首个确认该 FIN 的 ACK 在重发之后才出现在 R2 出口。DATA 重传、RX 物理丢弃、OOB、missed 及其他原网卡错误均为零。按原零重传门拒收。此次定位只覆盖 R1→R2 的长测复现。更早的反向单连接拒收仍缺包级证据。[预登记](2026-12-08-r770-45g-control-close-01.md) · [上一轮结果](2026-12-08-r770-45g-raw-eight-02-result.md)

## 观测验收

- 历史长测收据每侧记录 8 条 DATA 和 8 条控制连接终态。根据计划的 DATA 源端口与双方反向四元组还原对应的控制源端口。新运行保留 DATA 四元组，从两端固定 IP、独占 listener 和逐 listener 排除 DATA 源端口生成双向过滤器。新控制端口由 iperf3 动态绑定。离线 48 个合成包包含历史控制、DATA 和错误 IP，libpcap 只接受 16 个预期方向的控制包。正式收包和每条真实 SOCK_DIAG 控制元组精确匹配。DATA 元组命中为零。
- 两端 sudo 非混杂抓包，接口 eno17095np0，IPv4 TCP，snaplen 54 B，host 软件时间戳，纳秒 PCAP。每端记录 242 包，收到 242 包，内核丢包 0，tcpdump 和 bpftrace 均退出 0。双端对 IP、端口、seq、ACK、flags、窗口和 IP 长度推得的载荷长度做多重集比对，242 包全部吻合。保存每条流的 SYN 和 FIN；54 B 截断到 Ethernet、IPv4 和 TCP 固定包头。
- 原短测 smoke-01 的 4 Gbps 流通过网络门。采集在 SIGINT 停止路径最终退出 137，PCAP 缺内核丢包统计，观测拒收。保留原脚本和记录。停止信号改为 TERM 后，独立 smoke-02 双端各 226 包、内核丢包 0、抓包和 trace 均退出 0，网络与观测双通过。复用历史端口前等待 TIME_WAIT 退出。
- 两端采集前后保存 chronyc 和 realtime/monotonic 对照。正式发载前 chrony 报 R1 比参考时间慢约 1.033 ms，R2 快约 0.794 ms，保持各端原有时钟配置。跨端按序列和 ACK 对齐；下文间隔都来自单机。PCAP 使用 libpcap 的接口软件时间戳，TCP_INFO 终态来自 NETLINK_SOCK_DIAG。

## FIN 和 ACK 的证据

R1 发出最后一个 1 字节控制消息，随后发出无载荷 FIN+ACK。R2 抓包点收到该 FIN。R2 每条连接在原始 FIN 后 3.268–4.950 ms 又收到一次同序列号 FIN，每条流首次捕获到 ack=FIN seq+1 的 R2 出口 ACK 在第二次 FIN 后 7.0–13.5 µs。R1 两次 FIN 的单机间隔为 3.270–4.966 ms，重发后 28.6–44.0 µs 收到首个确认该 FIN 的 ACK。随后观察到 R2 发出自己的 FIN 和 R1 的最终 ACK。包头序列支持先收到原始 FIN、随后重发才观测到确认的结论。R2 首次收到 FIN 后是否及时进入 TCP 处理、何时安排 ACK，以及何处延迟仍有待内核侧定位。

R1 tcp_retransmit_skb 的八条记录均为 TCP_FIN_WAIT1，flags=0x11，end_seq=seq+1，err=0，与 PCAP 上第二个同序列号 FIN 精确配对。R1 每条对应的 SOCK_DIAG TCP_INFO 终态均为 retrans_total=1、bytes_retrans=0。FIN 占一个序列号，携带 0 B 数据。R2 无匹配重发事件，两个方向的 DATA 终态重传为零。前向原始 FIN 均出现在 R2 抓包点，首个确认该 FIN 的 ACK 均出现在两端。此证据将本次问题限定到首次确认未及时出现，未观测到出口 ACK 在回向消失。

| R1 控制端口 | R2 listener | FIN seq | 确认 ACK | R1 两次 FIN 间隔 ms | R2 重发 FIN 到首个 ACK µs |
| ---: | ---: | ---: | ---: | ---: | ---: |
| 36969 | 46370 | 3228732484 | 3228732485 | 4.624 | 8.3 |
| 59457 | 46371 | 3449719269 | 3449719270 | 4.892 | 11.2 |
| 34055 | 46372 | 1763843056 | 1763843057 | 4.107 | 13.5 |
| 42157 | 46373 | 1133456697 | 1133456698 | 4.646 | 9.4 |
| 35995 | 46374 | 653045415 | 653045416 | 4.738 | 7.1 |
| 43169 | 46375 | 2156836724 | 2156836725 | 3.270 | 9.8 |
| 36357 | 46376 | 4261757255 | 4261757256 | 4.966 | 8.3 |
| 34947 | 46377 | 3158775282 | 3158775283 | 3.594 | 7.0 |

正式样本使用 192.168.100.1/2 本地绑定、MTU 1500、RX/TX 1024/1024、1 MiB 窗口请求、256 KiB 写、175 µs 应用 pacing、850 MB/s 每 socket 上限和 1 秒预热。八条 DATA 在 q2–q9，每队列约 1,546 万包。双端无网卡新增错误或 swapout，预检和事后 NIC/服务身份一致。采集和 iperf3 子进程已退出，直连无 established 实验连接，生产 2121 保留。

## 排空时间对照设计

现有 iperf3 3.20 CLI 没有保留 DATA 和控制 fd 后再触发受控关闭的选项。下一轮用实验专用 Linux 小发载器，先在 loopback 验证结束状态、超时回收和完整的 TCP_INFO。随后用一个发送与一个接收进程各自管理八对 DATA/控制 fd，普通用户运行，复用当前 DATA 端口、八 RSS 队列、进程核组、1 MiB 窗口请求、256 KiB 写入、46 Gbps 总目标、850 MB/s socket 上限及 30 秒有效窗口。控制连接在两臂使用相同端口计划和消息顺序。

- 每个 DATA worker 在 30 秒截止后停止提交，记录最后一次写入和发送端 TCP_INFO，保留 DATA fd。发送端在既有控制连接发送各流累计字节，接收端收齐后给出 DRAINED。发送端确认本轮八条流的 DRAINED 齐全、八条 TCP_INFO 的 tcpi_notsent_bytes 和 tcpi_unacked 均为零，以该事件的单机 CLOCK_MONOTONIC 作为统一 t0。无法排空或字节不一致时取消并回收自有进程。
- A 在 t0 立即触发尾部控制消息和 shutdown(SHUT_WR)。B 在 t0+20 ms 触发同一个顺序。两臂都先发送相同的一字节终态消息，并紧接着对控制 fd 半关闭。数据 fd 在双边控制收尾完成后按同样顺序回收。记录 t0 到触发、最后消息到 FIN、首次 FIN 到首次 ACK、socket 重发和最终退出。保留实际 TCP_INFO、双端 PCAP 和 trace。20 ms 高于本轮观测的 FIN 重发间隔，用于隔离数据排空后延迟关闭的影响。
- 用相同 offered rate、实际接收负载和完整网络门做双臂比较。A 首先要复现同样的 FIN/ACK 序列，才能将 A/B 差异归因于排空后延时。若 A 已干净，只能确认自建工具在该模式干净，不能用它解释 iperf3 的原始现象。届时先对 R2 的同控制元组加入限定收包与 ACK 路径采样，或在独立 iperf3 实验构建里精确定位关闭点。原 iperf3 拒收收据继续有效。双向裸 TCP 都满足零控制和 DATA 重传、零网卡新增错误后，才推进 V3 发送诊断。

## 固定版本、命令与文件

输入 88f09282e5af7697c788de6ec21004d8f53ee093，正式样本固定预登记提交 b5265c871148f4789e2b1d1b7000dd4337952e22。两端相同 CMake RelWithDebInfo/Ninja 配置，server、download、upload 及 iperf3 的 SHA 与上一轮相同。相关 CTest 各 38/38，Python 各 51/51。一次性观测脚本放证据目录，双端 SHA-256 均为 f464b3b41a96d69124465b8559afb5839c8b7d384898e62a83ff0b0ed0f3c479。实际产物只提交任务文档，观察器与原始包头保留在服务器。

~~~bash
p=/home/Su/experiments/CPNetFlux/2026-12-08-r770-45g-control-close-01
python3 -B "$p/observe.py" smoke smoke-02
python3 -B "$p/observe.py" formal formal-01
python3 -B "$p/formal-01/verify-fin.py"
~~~

目录均为独立单次运行。两端证据根同上。R1 本地为 formal-01/r1-capture，R2 本地为 formal-01/r2-capture。各含 control.pcap、tcpdump.stderr、trace.txt、retrans.bt 和 observation.json。PCAP 两端 SHA-256 分别为 c0aad8ebea607a3e94b452c4ae1aae2428de846aba7a8ae74f808b19995f916f、51108d68d706d7c4a53f15f0245504ab7d3cd1eb05c788b87bd10a43c4ad1898。R1 的 formal-01/fin-join.csv 保存八条配对，formal-01/result.json 保存观测通过和网络拒收的判定。现有 TCP 运行器的 iperf3、队列、资源和 SOCK_DIAG 数据在两端 CPNetFlux 实验根的同名后缀 -formal-01 目录。两次短测原始路径同理。通用 ss 查询打印过 RTNETLINK 提示，TCP/IPv4 独立清理核查成功。
