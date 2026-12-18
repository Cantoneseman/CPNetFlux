# CPNetFlux 普通页首次触页与执行位置

输入 cf88227e3985d4bc7b6912cb9c13e7e677b65133。依据 receive-placement 的 80% 对照。R1 单写，R2 仅同步明确提交。实验文件放在 R1 /home/Su/experiments/CPNetFlux/2026-12-17-receive-locality 下的 rx-first-touch、artifacts 和 sustain。

## 范围和验收

- 在隔离的 25 GB 新文件 V3 明文 TCP 试验中，比较自然合并、相同绝对偏移切换后同步 256 KiB 提示、取消提示由 readv 首次触页，以及仅对同步普通页准备做每文件短期并发试探。以同步为受控基准，8 路网络、CRC、映射范围、租约与检查点不变。分别核算按需字节、准备、等待和读取成本。诊断出发时的空闲工作线程位置、执行字节和节点变化。保留真实拒绝路径与尾帧，失败不提前确认。
- 不改默认行为、TLS、verbs、Beta、分派策略、内核或网卡设置、挂载、绑核和限速。保留前轮实验。仅说明沿用现场配置，不能保证无历史调优。
- 影响 storage 的 mapped_file_window、tmpfs_receive_pipeline，core/io 的 receive_handoff、persistent_tree_transfer，mapped_file_window_test.cpp，receive-sustain/run.py，receive-25gb/{audit25,resume25}.py、必要的共用复算函数和 receive-first-touch 归档。
- 验证终止、先前拒绝、普通页与大页边界、计数、控制器退回、位置信号、断点及校验语义。双端 CMake / 定向 CTest、同版配置及二进制 SHA 一致、BACS 和链路空闲后显式绑定 192.168.100.1/2，普通 /dev/shm，25,000,000,000 字节，8 通道，CRC32C + 独立 SHA-256。双向诊断和关闭额外诊断的平衡四轮，全部准备和发布计时，另列 SHA。对照 CPU、窗口、缺页、OOB、丢弃、重传和吞吐。未验证稳健收益的开关不升为默认。

R1 开发定向测试 66/66 通过，ctest --test-dir build -j 1 -R 'ReceiveLocality|TmpfsPagePipeline|MappedFileWindow|MappedCollapse'。修改后的共用审计入口复算上轮 36 次完整传输，20 个 CSV 逐字节一致。每文件以 256 MiB 为一个普通页准备观察窗口，先观察最多 8 个窗口是否有 7 路以上重叠，才从 8 路试探至 6 路。只尝试获取闲置许可。许可等待超过任务时间的 10%、准备速度下降超过 2% 或单位 CPU 降幅不足 5% 即恢复，不重复收缩。阈值仅作实验假设。网络消费速度按诊断另算。

## 补充归因范围

在 fd424cc0a 的正式互传和诊断后，采样发现 shmem_add_to_page_cache 与自旋栈重合，且采样本身改变性能排序。为验证共享文件的影响，在 docs/experiments/receive-first-touch/ 增加独立的 inode_probe.cpp、复算脚本与结果。不改产品、系统配置和原测版本。R1 先验证微基准、提交推送，再同步同一提交至 R2 仅作本地验收。两端均在普通 /dev/shm 进行无网络的 8 线程对照，单文件分区和八个独立文件使用相同文件偏移与载荷，分别测首次同步准备加复制、直接写入，以及已触页的重复复制。检查完整数据、轻缺页、计时和顺序平衡。多文件仅用于分离共享路径，不用作产品吞吐或省略归并成本的方案。
