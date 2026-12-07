# R770 短负载发送与接收队列诊断

输入 5589c42。使用 1 GiB 冷事务，对比已有四流相位、无初始相位和普通页，复用大页 runner 的固定 RSS q2–q5、NIC 本地避核和直连地址。独立 TLS 按方向比较普通页与私有大页，保持控制和数据 TLS、token、SHA 和 CRC32C。两组沿用四流、256 KiB DATA、1 MiB 接收缓冲请求、每流 1.5 GB/s、16 块 checkpoint。实验不调整 NIC、路由、生产服务或共享 tmpfs。

拟修改 SenderPacer 调用处的诊断开关、大页 runner、尺寸登记和私有挂载参数校验。发送计量使用实验端口的 net_dev_queue / net_dev_start_xmit 短窗桶和逐连接重传，结合 RX IRQ、NET_RX、RSS、OOB 和资源收据。短台阶的控制/候选至少要同时改善实验连接丢包和完整任务时间，才进入前向 5 GiB 验证。正式前向沿用 35 Gbps 及零错误门。通过后才进入双向各五对 40 Gbps 和 8 GiB 稳态。可分配独立窗口验证 8 GiB 中断恢复和星光受管四流。实测保留失败样本，提交并核对双端构建 SHA 及远端提交。
