# CPNetFlux 普通 TCP 文件接收成本与持续速率

输入 e6dfe5bacb587adf3e2607875104744582e46141，前轮数据见 [25 GB](../experiments/receive-25gb/README.md)。继续 V3 TCP，原生 RDMA 另线保留。首轮目标是定位开销和筛选一个可撤回的改动。R1 85、R2 82 Gbps 为下一阶段期望，双向 90 为后续目标。

## 设计与边界

1. P0 分离帧头与载荷的线程 CPU，计实际 recv/readv 次数、短读、字节与中断。按早期、回退、后期与收尾联合观察准备、读取和逐连接压力。另做进程栈采样，区分复制、TCP、软中断和页开销。采样占比不能直接换算墙钟节省。
2. 先单独筛选顺带读取下一帧头。仅在显式启用的新传输、同一 V3 租约内启用，最多缓存一个 64 B 帧头，载荷仍直接落入已取得的可写文件区域。保留短读和完整帧校验，切换接收线程时由同一租约持有缓存。不等待下一帧，不扩大 DATA 或修改协商。
3. P0 普通页过渡只排队范围描述符，以已就绪字节、实测准备耗时与失败信号限制预备深度。先验证可隐藏多少同步等待，争用时撤回并由读者接管未开始的工作。P0 调度先看每连接交付率、重传增量、窗口受限与积压，并区分页慢和网络慢。仅调整未下发范围，避免用最终 NAPI ID 作规则。
4. P1 再评估 512 KiB / 1 MiB 显式双端协商、NUMA 与缓存，最后做自动选择。广域网需独立 RTT、在途字节与恢复实验。

非目标包括改变默认路径、断点/检查点、TLS、verbs、Beta、网卡、系统网络与大页策略、挂载、绑核和限速。沿用现场设置，快照相同仅证明本批未变。

## 文件和验收

R1 唯一写入。涉及 docs/ROADMAP.md、本任务、framed_data_socket、persistent_data_session、persistent_tree_transfer 对应头和实现，tests/unit/persistent_data_session_test.cpp，docs/experiments 下 receive-sustain/run.py、receive-25gb/audit25.py 和 tcp-cost/。原始证据留在 R1 的 /home/Su/experiments/CPNetFlux/2026-12-17-receive-locality/{artifacts,tcp-cost,sustain}。
两端同提交配置与 SHA 后才互传。CMake 构建、CTest 定向帧处理/恢复/检查点/页流水线，覆盖截断、短读、错误帧、禁用路径与 CRC。25,000,000,000 字节普通 tmpfs，直连显式绑定，8 通道明文 TCP、CRC32C 和逐文件独立 SHA-256。先诊断，再关闭额外诊断做四轮 AB/BA，分别报端到端、校验时间、CPU、缺页、网络压力与波动。未能稳定改善则保持关闭。

R1 开发验证使用 cmake --build build -j 16 与 ctest --test-dir build -j1 -R 'PersistentSessionTest|FramedDataSocketTest|ReceiveHandoff|PersistentTreeRangeTest'。首跑 97/98，新 ERROR 夹具误带载荷和成功状态，改为零载荷与错误码后 98/98。原协议验证保持不变。旧 25 GB 审计 47 次，导出 CSV 与旧归档逐字节一致。
