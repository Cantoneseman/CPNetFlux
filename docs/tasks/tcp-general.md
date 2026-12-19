# 3.7 通用 TCP 传输与真实入口

输入 d15c3550c，归档 bcd805748，保留冻结点。阶段 4 暂停。R1 单写，R2 只按明确提交快进构建，后台 SSH，外部负载或用户传输优先。

P0 先让正常单文件下载按真实大小、分块、通道和目标资源选择路径。统一服务端分段、工作队列与接收租约核验。解除 handoff 大小断档。显式同值选项可复用默认，冲突时保留用户意图。摘要拆分请求、协商、执行字节和回退。检查 CLI、独立下载工具、桌面 agent、安装服务、目录、上传、TLS 和恢复，分开记录适用范围。非目标包括更改系统或网卡、限速、绑核、改变安全协议及持久化和恢复语义、Beta、打包发布。

影响 include/cpnetflux/core/io 下 tcp_download_plan、tapered_ranges、receive_handoff、persistent_tree_transfer，src/core/io 下 persistent_tree_transfer、dynamic_file_queue、tree_transfer_client，src/core/chunk/range_planner、src/protocol/control/control_server、src/config/tree_transfer_options、src/apps 下载入口及相应配置、单测、脚本与文档。先做边界和随机检查，再跑两端同版 CTest、配置和 SHA 门禁。普通 tmpfs、V3 TCP、CRC32C、全文件独立 SHA，留存路由、接口和负载记录。8 GiB、16 GiB、25 GB 优先，其他大小及非对齐长度另列。R2 普通 tmpfs 容量约 30.77 GiB，32 GiB 只能做计算与租约验证。25 GB 沿用 3.6 预先门槛与独立复测，其余小矩阵先验证可用性，不混同推广验收。异常、资源不足和未覆盖项明确披露。

## 第一轮 P0 开发

同一边界函数用于生成、队列和租约核对，按通道份额生成 2～4 轮，签名偏移上限内先除后乘。TCP 可选能力版本 2，旧端继续 V3。接收端拿到实际目标描述符后检查大小、资源和大页供应，限制大页路径时保留独立机制。普通命令及显式同值选项共用默认值，独立工具可显式请求 auto 并保留 Full 和原检查点设置。日志新增协商、直收、普通页、大页、分片字节和缓存范围。
初测 201/202，恢复时禁止 mmap 破坏既有回归要求，修正为保留普通页恢复直收、排除大页和 handoff。新增饱和与多通道排空后 204/204。命令见 docs/experiments/tcp-freeze/build.sh，双机验收由 docs/experiments/receive-sustain/run.py 的 bare-default-general-* 分组执行。
