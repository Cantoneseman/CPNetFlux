# TCP 单文件分配与持续接收
输入 577ad0f88c9c2bad523b267b52c3603626a38cd5。初版脚本只测连续区、另一次固定布局与顺序混杂，均不纳入。R1 单写，双端同步明确提交。实验放在 /home/Su/experiments/CPNetFlux/2026-12-17-receive-locality 下 partition 与 artifacts。
1. 扩展 receive-first-touch/inode_layout_probe.cpp、audit_inode_layout.py，8 线程 2 GiB 同一页策略，连续、交错、按线程节点分区及独立临时文件完整合并，平衡配对，分开核算 CPU、缺页、栈和内存计数。再验证同文件映射内的准备顺序，不改变已授租约。
2. 针对 receive-sustain/run.py、tcp-partition、core/io、storage、测试和相关报告，区分普通映射、预建映射和匿名目标，独立核算读取、CRC、准备、状态与内存流量。结合证据决定读取实验。
3. 有界混合与未领取租约离线预测、平衡验收。全部默认为关。保留 V3、检查点、恢复、Beta 和原有配置，不绑核、限速或改系统网络、大页与挂载。两机同版本同构建指纹、定向 CTest，BACS 结束和直连空闲后 25 GB 普通 tmpfs、8 路明文 TCP，显式绑定直连，CRC32C 与独立 SHA。计入所有文件准备和发布，独立复读单列。记录每轮供给、合并及网络健康。沿用现场设置不能排除历史调优。
