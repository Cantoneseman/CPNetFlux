# 3.7 通用 TCP 传输与真实入口

输入 d15c3550c，归档 bcd805748，保留冻结点。阶段 4 暂停。R1 单写，R2 只按明确提交快进构建，后台 SSH，外部负载或用户传输优先。

P0 先让正常单文件下载按真实大小、分块、通道和目标资源选择路径。统一服务端分段、工作队列与接收租约核验。解除 handoff 大小断档。显式同值选项可复用默认，冲突时保留用户意图。摘要拆分请求、协商、执行字节和回退。检查 CLI、独立下载工具、桌面 agent、安装服务、目录、上传、TLS 和恢复，分开记录适用范围。非目标包括更改系统或网卡、限速、绑核、改变安全协议及持久化和恢复语义、Beta、打包发布。

影响 include/cpnetflux/core/io 下 tcp_download_plan、tapered_ranges、receive_handoff、persistent_tree_transfer，src/core/io 下 persistent_tree_transfer、dynamic_file_queue、tree_transfer_client，src/core/chunk/range_planner、src/protocol/control/control_server、src/config/tree_transfer_options、src/apps 下载入口及相应配置、单测、脚本与文档。先做边界和随机检查，再跑两端同版 CTest、配置和 SHA 门禁。普通 tmpfs、V3 TCP、CRC32C、全文件独立 SHA，留存路由、接口和负载记录。8 GiB、16 GiB、25 GB 优先，其他大小及非对齐长度另列。R2 普通 tmpfs 容量约 30.77 GiB，32 GiB 只能做计算与租约验证。25 GB 沿用 3.6 预先门槛与独立复测，其余小矩阵先验证可用性，不混同推广验收。异常、资源不足和未覆盖项明确披露。

## 第一轮 P0 开发

同一边界函数用于生成、队列和租约核对，按通道份额生成 2～4 轮，签名偏移上限内先除后乘。TCP 可选能力版本 2，旧端继续 V3。接收端拿到实际目标描述符后检查大小、资源和大页供应，限制大页路径时保留独立机制。普通命令及显式同值选项共用默认值，独立工具可显式请求 auto 并保留 Full 和原检查点设置。日志新增协商、直收、普通页、大页、分片字节和缓存范围。
初测 201/202，恢复时禁止 mmap 破坏既有回归要求，修正为保留普通页恢复直收、排除大页和 handoff。新增饱和与多通道排空后 204/204。命令见 docs/experiments/tcp-freeze/build.sh，双机验收由 docs/experiments/receive-sustain/run.py 的 bare-default-general-* 分组执行。

## 第二轮入口与观测

基于 4815c077d，修正帮助文本和诊断模式中残余首轮 8 段常量，补充服务端尾段换派计数、handoff/缓存和协商未启用原因。保持八路路径不变，非八路准备反馈限定为实际通道上限。独立客户端无策略命令在适合时自动选择大帧和调度，保留 full 复核及原检查点设置。桌面 agent 下载显式请求 auto，兼容 256 KiB DATA 时采用已有 TLS 帧读取，保持 token、证书校验、数据 TLS、通道和检查点，禁止明文专用机制。安装服务默认 4、上传协议、打包和阶段 4 不变。
范围为首轮代码加 src/main.cpp、src/apps、storage/tmpfs_receive_pipeline、desktop/agent/cpnetflux_agent.py、desktop/tests/test_agent.py、相关头文件、单测、回环和验收脚本。门禁包含首轮 378 项、手工覆盖及旧独立工具兼容、TLS+token 桌面参数、真实磁盘和尾块、双机 25 GB 复验。

入口本机验证通过 212 项定向 CTest、18 项 agent 测试，调整独立命令显式同值选项后再过 59 项。entrypoints.py 回环七组含桌面命令生成器加 TLS 和 token、独立工具、磁盘、双路、四路、强制 full 及 fsync_file_and_dir 等。磁盘与内存文件系统用独立临时目录，SHA 一致。回环 RX 计数不可用时如实记录 rx-counters-unavailable。下一轮先按同版门禁验证多大小和正式 25 GB。

da9d6c01d 远端回读一致。R1 扩大 CTest 后 389/390。新增排空测试错误假设启用尾调度后必须按偏移领取，依法换派的第一个偏移由 11274289152 变为 15032385536。未据此同步或互传。改为逐租约核对冻结身份、去重并按文件顺序核实连续覆盖，独立受控慢通道另断言换派次数和字节。不改运行时代码。R1 定向测试按 until-fail:100 重复通过。

## 第三轮配额与失败保护

ebf4d8ba8 已同版通过两端 390/390，edge 先完成 24 次双向样本。25 GiB 的第 25 次在 R2 接收失败，显示 persistent completion identity mismatch。独立重现 repro1 返回 Disk quota exceeded。两次失败分别仅余约 532 KiB 和 48 KiB 用户配额。R2 /dev/shm 实际硬上限 26434863104 B，挂载余量不能代表用户余量。第一条错误为何被遮蔽有竞态可能，不强断同因。两次失败必须归档，不计速度。

修复范围为接收事务、错误优先级、容量测试、run.py 资源检查和验收脚本。仅查询普通 tmpfs 用户配额，无设置写入，新增大文件开始前的容量门，保留已存在输出与恢复优先，不能将已占用部分再次记作新文件。目标为超配额传输在载荷前明确报错，保留失败及原有完整性语义，可容纳的 25 GB 保留高速路径。复测双机门禁、可容纳的单文件和恢复，超限只报边界/拒绝，不报性能。阶段 4 继续暂停。

R1 83 项通过。新文件取挂载可用与用户硬配额余额的较小值。大页预备附加空间余量 max(64 MiB, 长度/32)，可用内存另留 max(256 MiB, 长度/8)，普通页和未启用配额的平台保留 fd、系统写入和校验保护。配额是快照，不预留；并发用量仍由内核裁决。旧版 25 GB 仅按挂载空间的 1/16 附加空间条件在真实配额下会多要求约 129 MB，改为 1/32 后 25 GB 仍额外留出约 781 MB。
