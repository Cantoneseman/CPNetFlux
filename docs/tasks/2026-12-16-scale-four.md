# CPNetFlux 文件规模翻倍与四工具基线

2026-12-16，输入版本 `1ea5392ffbd6d48e90822fc3d1d466fb89ec6ee1`。[完整对照与范围](../experiments/2026-12-16-scale-four/README.md) · [样本](../experiments/2026-12-16-scale-four/samples.csv) · [分组](../experiments/2026-12-16-scale-four/summary.csv) · [验收索引](../experiments/2026-12-16-scale-four/evidence.json)

## 目标与验收

在 R770 双机上按相同计时口径重测 8 GiB，并检验 16 GiB 的排序、方向差和文件分布效应。覆盖上一轮 7 个工作集和新增 5 个工作集。每个方向、负载和配置至少 3 个合格样本，8/16 GiB 单文件 CP 各有 6 个。开始前把范围、文件和非目标写入实验目录的 scope.md。本次只交付本文、同名实验目录内的脚本和结果。没有修改产品算法、安装系统包或改变网卡参数。本次仅验证所列临时文件系统和 TCP 负载，不能认定生产就绪、磁盘落盘性能或原生 verbs 性能。

## 结论

- CP 在 24 个负载与方向组合中的 23 个中位数最高。唯一例外是 1024 × 4 KiB 正向，rsync 7446 文件/秒，CP 7434 文件/秒，差量在样本波动内。反向为 CP 8184、rsync 7612 文件/秒。
- R1→R2 单文件从 26.86 降到 24.30 Gbps，中位用时 2.56 到 5.67 秒。R2→R1 从 54.80 到 56.40 Gbps，用时 1.25 到 2.44 秒。两方向的 8 和 16 GiB 取值范围各自重叠。各批按文件分布分段测试，单文件补测颠倒了两个大小的顺序。没有配对随机化，9.5% 的下降只能描述本批次。正向 16 GiB 三次初测中位 21.78，三次复测中位 25.30，汇报全部六次的中位数。
- 保持 8 文件时，正向吞吐变化 −18.7%，反向 +8.3%。保持每文件 1 GiB 并把个数从 8 增至 16，正向 −17.7%，反向 +4.9%。多文件优于同总量单文件、R1 接收快于 R2 接收的趋势延续。16 GiB 拆成 8 文件，相对同总量单文件提升 70.2% / 45.3%。最高有效单次 83.86，最高配置中位 81.94 Gbps，均为 8 × 2 GiB 反向。
- 16 GiB 单文件 CP 两端合计整机 CPU 核秒/GiB 为 3.41 / 1.98，tx 自动为 15.71 / 12.17，按吞吐最快的 GridFTP 配置为 1.23 / 1.16。tx 自动在两方向的接收端 OOB 中位数为 10086 / 23567，CP 为 0 / 296。CP 仍有重传、OOB 和方向差，结果不支持无损或跑满 100 Gbps。
- 每笔独立验算单列。CP 的 16 GiB 单文件接收端 SHA-256 另需 11.92 / 11.13 秒，计入后中位速度为 7.82 / 10.13 Gbps。外部核验仅服务于实验，产品依然使用 V3 分块校验。CP 客户端轻缺页数从约 210 万翻到约 422 万，16 GiB 连续写入的接收机 CPU 时间为 43.41 / 18.77 核秒。结合[既有函数采样](2026-12-16-receive-hotspots.md)，下一步应在相同 16 GiB 下交错测单文件与 8 文件，并对比 R2 接收时的缺页、页缓存锁和 CPU 所在 NUMA 节点。计数关联尚不足以单独判定根因。

## 实验约束和公平性

在 R770-1 项目根目录执行。两端使用同一提交已构建并安装的 RelWithDebInfo/Ninja 程序，重新验证安装记录、配置、版本、三个二进制和 build-info 哈希。主程序 SHA-256 为 `8126476d2c4269cba655f92c29cd668ea7d642869cbb17898d9d12c8944a8633`。每批再次核对工作树、对照程序哈希、两端可用内存和 tmpfs。普通 /dev/shm 初始可用约 61 / 31 GiB，同一时刻仅一个方向。源用 AES-CTR 确定性字节流或 SHAKE256 生成。相同工作集两个方向和所有轮次均核对文件列表摘要。混合组为 512 MiB × 1、4 MiB × 126、64 KiB × 128。源数据准备与服务启动在客户端计时外，每次使用全新目标，无续传和复用已写文件。全量客户端墙钟包括协议握手、工具自身的探测、校验、写入及完成。源摘要、接收端独立逐文件哈希和清理另计。速率按有效字节计算，1 GiB = 2^30 字节，1 Gbps = 10^9 bit/s。

管理走 SSH。直连地址 192.168.100.1 与 192.168.100.2，设备 eno17095np0，MTU 1500，收发 Ring 均为 1024，拥塞控制 cubic。五个正式批次的网络快照前后及跨批一致，哈希记录在索引中。保留已有系统配置，无法证明恢复过出厂或系统初装值。各工具在相同网络环境下运行，无手调 RSS、网卡、绑核、特殊大页或 CP 限速。

- CPNetFlux 使用安装版 download，显式 local bind，V3 自动 8 路、256 KiB 帧、CRC32C、无压缩和数据 TLS，默认接收路径，不启用实验 worker 或 pool。未要求同步持久化。
- Globus GridFTP server 13.28-1、globus-url-copy 10.13-2build3。两端临时服务绑定指定控制和数据接口。每批按项目脚本创建临时 GSI 身份、刷新代理并检查寿命，验证两个登录和完成标识，使用 fast、256 KiB、DCAU N，目录请求 4 路文件并发。所有场景测 1、4 流，1 GiB 单文件另测 8 流。主表取每格 GridFTP 实测配置中位数最大者，完整表保留逐配置数据。
- [jolynch/tx 固定源码](https://github.com/jolynch/tx/tree/6dfb3fcee085213e294a65c8ea89e644b7dc96f7)，Go 1.26.12。客户端无绑定选项，构建时仅覆盖 Dialer.LocalAddr，两个主机共用同一哈希。服务显式指定监听并关闭 60 秒闲置退出。recv copy 自动模式保留链路探测、压缩选择、校验和同步，默认结果的窗口均为 none。另测 tx 8，指定并发 8 且关闭压缩，并发与压缩两个因素一起改变，不能分离贡献。dials 是包括探测在内的累计建连次数。临时文件系统没有断电持久性。
- rsync 3.5.2 使用只读 daemon、显式地址和 -r 全量拉取，未叠加 SSH、压缩或手工并行。各工具同步和校验语义不同，结果适用于这些命令。

## 准入、异常及复算

五个正式批次共 406 次尝试，404 次完成并逐文件通过 SHA-256。剔除混入其他连接的 8 次，得到 396 次、80,256 个文件、2.754 TiB 的合格传输。对照要求同名同大小内容完全一致。额外检查双端 socket 关闭事件匹配、IP、服务端口、字节下限和协议开销上限、接口字节下限、交换区写出和物理错误。控制和探测都会计入网络成本。短窗口整机 CPU 含监测和后台负载，不能当作精确进程 CPU。GridFTP 客户端为第三方控制器，不能把其进程 CPU 与接收机进程对等比较。

初始分析将物理丢弃也作为排除项，发现 tx 自动的 8 × 1 GiB 正向三次都有接收物理丢弃。为展示运行过程的真实代价，主表保留有丢弃、重传或 OOB 且完整校验的传输，所有工具同规则。7 笔出现物理丢弃的样本均为 tx 自动正向。另在 summary.csv 记录剔除物理丢弃后的 clean_n 和 clean_median，零样本留空。没有静默排除低速样本。

smoke、core、main 为调试批，不并入正式结果。遇到 tx 空闲退出、连接事件队列溢出后，正式批次保持监听并持续采集。run 的旧辅助程序把 GridFTP 监听期限设为 30 分钟，等候共享链路导致两次连接被拒，单列为失败，核对代理后恢复同一配置并重测。后续批次把服务上限延长到 5 小时。retry 的管理 SSH 在最后一笔中断，重新连接后验证远端进程结束、目标摘要、前后快照与双机清理收据齐全。首批原始日志的 accepted 180 实为尝试数，按 JSON 逐笔复算。原始收据位于 R770-1 的 `/home/Su/experiments/CPNetFlux/2026-12-16-scale-four`，服务日志分布于两机同名目录。两端无遗留实验凭据或本次 tmpfs 目录。

### 复现命令

从项目根执行。使用已固定输入版本，双端同路径安装和核验文件 `$D/1ea5392ff.id`，包含完整提交、构建配置及安装根目录下三个程序和一份 build-info 的 sha256sum。先按 [构建脚本](../experiments/2026-12-16-scale-four/build-tx.sh) 准备 tx。运行新批次必须使用未占用的名称，分析已完成批次只需最后一条命令。脚本依赖项目 tools/perf 和两台机器已有的 Globus 环境。

```bash
D=/home/Su/experiments/CPNetFlux/2026-12-16-scale-four
python3 -m py_compile "$D/reproduce.py" "$D/analyze.py"
python3 -Bu "$D/reproduce.py" run double:3:cp,tx,g1,rsync,tx8 large:3:cp,tx,g1,rsync,tx8 wide:3:cp,tx,g1,rsync,g4 multi:3:cp,tx,g1,rsync,g4 many:3:cp,tx,g1,rsync,g4 quarter:3:cp,tx,g1,rsync,g4
python3 -Bu "$D/reproduce.py" rest one:3:cp,tx,g1,rsync,g4,g8,tx8 mid:3:cp,tx,g1,rsync,g4 mini:3:cp,tx,g1,rsync,g4 mix:3:cp,tx,g1,rsync,g4 tiny:3:cp,tx,g1,rsync,g4 small:3:cp,tx,g1,rsync,g4
python3 -Bu "$D/reproduce.py" fill double@2:1:rsync,tx8,g1 large@1:1:g1,rsync quarter@2:1:g1,g4
python3 -Bu "$D/reproduce.py" extra large:3:g4,cp double:3:g4,cp
python3 -Bu "$D/reproduce.py" retry double@2:1:rsync large@2:1:g4 large@1:1:cp
python3 -B "$D/analyze.py" "$D/report" run rest fill extra retry
```

验收执行了脚本语法检查、冒烟、整轮矩阵、五批原始收据审计和独立复算，汇总文件逐字节一致。仓库只保留轻量统计和复现脚本。
