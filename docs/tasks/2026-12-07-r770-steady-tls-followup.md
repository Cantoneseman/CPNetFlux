# R770 8 GiB 稳态与四流 TLS 发端平滑

输入为 43ecb3d0fb87a246b674bc1a0f68b8af22a9b6e0。沿用已通过的 5 GiB 明文验收和约 63 ms 的 8 GiB 前向缺口。保留独立明文和 TLS 收据。

- 明文诊断按四元组和分段数据量关联发送准入、发送完成、接收写入、TCP 窗口等待与最慢 lane。利用独立诊断样本查明首要差异，再决定是否有可追回约 63 ms 的单一候选。正式 8 GiB 双向均须至少 40 Gbps。
- TLS 先定位历史两次 DATA 重传所处区间，再用独立显式选择让四条加密 TCP 数据连接叠加已有 socket ceiling。检查 socket 选项回读和逐 lane 计数，同时保留应用 pacing、TLS 与恢复。每方向三个至少 30 Gbps 的零错误样本用于验收。
- 预期影响 persistent tree、framed DATA socket、现有 TLS 集成门禁及 R770 启动和采样脚本。完成 CMake/CTest 后固定提交，R2 同配置构建，核对 server/download/upload SHA-256 再跑。
- 保持直连绑址、双端 RX/TX 1024/1024、四流、256 KiB DATA、1 MiB SO_RCVBUF 请求、每流 1.5 GB/s、CRC32C、1 MiB 校验块/16 块续传记录、禁用压缩。正式样本保留独立 SHA、V3 校验结果、零 RX/TX/OOB/missed 和逐 socket TCP 重传、限额和清理证据。准备纳入整任务时间。
- 生产服务和系统网络设置沿用现场值。本轮范围不包含 RDMA、共享发送额度、整文件预触页或 direct-to-mmap。受管站点使用独立既有功能证据。100G 专线与持久化验收单列现场条件。

明文无剖析复核使用单独的 tail-steady-recheck 运行名。R2 同核 2 GiB 冷写的复制阈值候选三对均退化，频率/内存布局保持现场，复核沿用默认 libc。四个 runner 文件仅注册本轮 8 GiB 收据及同一 startup 路径，另固定每方向各一条且均通过 40 Gbps 门。原 5 GiB 矩阵与旧 8 GiB 收据继续独立存档。
