# CPNetFlux 100G 专线与真实存储验收

当前 R770 已验收的是固定配置下的 5 GiB 明文内存文件任务双向中位 40 Gbps 和独立四流 TLS 双向各三次 30 Gbps。R770 的 8 GiB 明文阶段另以显式开启 checkpoint 编码缓存通过了双向 40 Gbps 候选门，范围是四流 TCP 与私有 tmpfs。缓存默认关闭，且现场本页的持久化路径采用 pwrite 和 fsync_file_and_dir。[8 GiB 结果](../tasks/2026-12-07-r770-8g-checkpoint-final-result.md)。现场每条 100G 线路分别验收；10 条线路的汇聚吞吐另测，单任务跨线路使用需现场核验路由、流分布及项目调度能力。见[阶段证据](../tasks/2026-12-07-r770-steady-tls-followup-result.md)。

## 现场条件

两端管理员提供测试节点、管理 SSH、数据 IP、对应 NIC、批准的方向和发载时段、控制与实际 DATA 端口白名单、线路配额、路径 MTU 及专线丢弃计数。确认发送、接收节点和存储卷的独占或可隔离窗口。广州星光接入还需正式网关、平台账号映射、授权目录挂载和受管站点身份。运行时先固定提交，同一构建配置编译，比对 server、download、upload 的 SHA-256。预置站点认可的 CA、证书与 token 文件，按该线路确认 DNS SAN 和双向证书验证。下面的 shell 片段分别在所述主机执行，变量填实际值，日志目录提前创建并限制为当前账号可写。两方向交换节点角色，使用独立日志和新目标文件。

### 1. 路由与原始 TCP

两端填写各自 local_ip、peer_ip、iface、out。并在每轮结束执行同样快照，日志 suffix 由 before 改成 after。若有共享主机流量，用实验四元组收集 TCP_INFO/INET_DIAG 终态以及实际 RSS 队列和 IRQ，不以主机级重传替代。

~~~bash
snapshot() {
    ip route get "$peer_ip" from "$local_ip"
    ip -s link show dev "$iface"
    ethtool "$iface"
    ethtool -g "$iface"
    ethtool -S "$iface"
    tc -s qdisc show dev "$iface"
    nstat -az
}
snapshot >"$out/net.before.txt" 2>&1
~~~

先用短任务核实地址和许可，再运行 60 s 的独立线路核验。iperf3 收端使用 rx_ip，发端使用 tx_ip；raw_port 为获准的空端口。测试中在两端以数百毫秒为间隔采集实验连接的 ss -tin 快照，并保留接收端 JSON、发端读数和交换侧计数。

~~~bash
# 收端
iperf3 -s -1 -B "$rx_ip" -p "$raw_port" -J >"$out/iperf.receiver.json"
# 发端。在收端进入监听后执行
iperf3 -c "$rx_ip" -B "$tx_ip" -p "$raw_port" -P 4 -O 5 -t 60 -J \
    >"$out/iperf.sender.json"
~~~

将 95 Gbps 接收有效字节速率、60 s 和双方向作为现场建议门，第一轮与现场方固定。核对物理链路、交换侧丢弃、RX missed/OOB、错误、实验 socket 重传和实际队列。四流不足时按预登记的流数对照，记录每流、接收窗口和 CPU/队列。100 Gbps 的带宽时延积为每 1 ms RTT 约 12.5 MB 总在途，现有固定接收参数仅是 R770 基线，异地用实测 RTT 与 TCP 窗口验证。高负载原始 TCP 若重复丢包，先用现场队列和专线证据定位，保留失败行。

### 2. 真实存储独立验收

95 Gbps 对应 11.875 GB/s。60 s 至少传 712.5 GB，100 Gbps 对应 750 GB。整任务含建连、最终提交，建议单个真实数据集至少 750 GB，同时要求报告持续 DATA 区间和整任务耗时。为每方向提前给源和新目标卷保留容量、事务文件和检查点空间，覆盖同卷独立写入探针与残留恢复；不要把共享 tmpfs 或缓存读速率算成磁盘。目标探针文件必须独占且尚不存在，写满后 fsync，测试后只移除该文件。大卷测试先获得容量与并行 I/O 配额，再按现场文件系统的 direct I/O 条件执行。

~~~bash
# 发送端，read_probe 是授权的已有实盘文件，至少 768000000000 字节。
findmnt -T "$read_probe"
test "$(stat -c %s -- "$read_probe")" -ge 768000000000 && \
    fio --name=cpf-source-read --filename="$read_probe" --readonly \
    --rw=read --ioengine=libaio --direct=1 --bs=1m --iodepth=32 \
    --size=768000000000 --output-format=json --output="$out/disk-read.json"

# 接收端，write_probe 是本轮获准使用的独占新路径，父目录已存在。
findmnt -T "$(dirname -- "$write_probe")"
df -B1 -- "$(dirname -- "$write_probe")"
test ! -e "$write_probe" && test ! -L "$write_probe" && \
    /usr/bin/time -o "$out/disk-write.wall" -f '%e' \
    fio --name=cpf-target-write --filename="$write_probe" \
    --rw=write --ioengine=libaio --direct=1 --bs=1m --iodepth=32 \
    --size=768000000000 --end_fsync=1 --refill_buffers=1 \
    --output-format=json --output="$out/disk-write.json"
~~~

使用含同步的独立墙钟复核实际写入速率，核对存储服务计数和发送源确实来自盘。保存测试文件和来源的大小、容量、挂载、配额与 CPU 证据。若现场文件系统不支持此 direct I/O 组合，现场方需给出等价的冷读与持久写口径。

### 3. V3 持久化整任务

下面命令以当前代码的四流、每流 1.5 GB/s 为现场功能与持久化起点。发送端 src_root 下的 source_alias 是获准的相对目录。dest 是接收端本轮新目录。同一软件采用 POSIX pwrite 和文件及目录 fsync，实验 mmap 模式要求 commit_sync_policy=none。tls_name 必须与发端证书身份一致，路径指向各自端私有凭据文件。运行时日志不记录凭据内容。先用小文件验证端口和身份，之后从真实盘运行。

~~~bash
# 发送端。以专用 SSH 窗口或专用服务单元前台运行，记录此实例 PID。
env CPNETFLUX_SENDER_PACING_BYTES_PER_SECOND=1500000000 \
    CPNETFLUX_TCP_KERNEL_PACING_BYTES_PER_SECOND=layered-tls-2000000000 \
    ./build/cpnetflux-gridftp-server --host "$tx_ip" --port "$control_port" \
    --data-port-base "$data_port_base" --root "$src_root" --access-policy read-only \
    --connections 4 --link-set-max-links 4 --data-transport tcp \
    --checksum crc32c --chunk-size 1048576 --buffer-size 65536 \
    --tls-mode required --data-tls-mode required --tls-client-auth required \
    --tls-cert-file "$server_cert" --tls-key-file "$server_key" --tls-ca-file "$client_ca" \
    --auth-mode token --auth-token-file "$server_token" --event-log "$out/server.events.jsonl"

# 接收端。仅在首次运行创建新目标，恢复测试沿用目标以及同一个源。
mkdir -- "$dest" && \
    /usr/bin/time -o "$out/client.wall" -f '%e' env \
    CPNETFLUX_RECEIVER_PAYLOAD_EXECUTION=inline \
    CPNETFLUX_EXPERIMENTAL_DOWNLOAD_WRITE=pwrite \
    CPNETFLUX_EXPERIMENTAL_DIRECT_MMAP_RECEIVE=off \
    CPNETFLUX_TCP_RECEIVE_BUFFER_BYTES=1048576 \
    ./build/cpnetflux-tree-download-client --host "$tx_ip" --port "$control_port" \
    --local-bind-address "$rx_ip" --source-dir "$source_alias" --dest-dir "$dest" \
    --connections 4 --file-parallelism 4 --control-reuse worker --data-session-reuse tree \
    --file-scheduling dynamic --data-pending-window 2 --data-frame-bytes 262144 \
    --data-transport tcp --compression off --checksum crc32c --chunk-size 1048576 \
    --buffer-size 65536 --range-checkpoint-batch-chunks 16 \
    --manifest-flush-policy every_n_chunks --manifest-flush-interval-chunks 16 \
    --final-verify-policy verified_chunks --commit-sync-policy fsync_file_and_dir \
    --posix-write-strategy direct --file-io-buffer-size 0 \
    --tls-mode required --data-tls-mode required --tls-server-name "$tls_name" \
    --tls-ca-file "$server_ca" --tls-cert-file "$client_cert" --tls-key-file "$client_key" \
    --auth-mode token --auth-token-file "$client_token" --reconnect-attempts 0 \
    --json-summary "$out/client.summary.json"
~~~

源目录与目标分别按同名相对路径生成独立 SHA-256 文件清单，源哈希准备、外部目标读回和清理单列。令 tree 为本端待核对目录，out 为目录树之外的绝对日志目录，再比较两端文件清单。保留真实 V3 摘要和完成事件。每次验收应检查控制/Data TLS、逻辑字节、CRC32C、完整树和发布状态、文件与目录同步、NIC、逐 socket 重传、峰值内存、交换与清理。另一次中断测试仅终止本轮受控客户端，在至少一次检查点后重新调用相同客户端命令并追加 --resume，使用独立摘要文件，核对跳过的已验证范围与最终 SHA。普通重跑使用新目录。

~~~bash
set -o pipefail
(cd -- "$tree" && find . -type f -print0 | LC_ALL=C sort -z | xargs -0 -r sha256sum) \
    >"$out/tree.sha256"
~~~

通过上述三个阶段后再做 45/50/95 Gbps 的软件晋级。已验证的四流乘 1.5 GB/s 只有 48 Gbps 的有效载荷预算，2 GB/s socket ceiling 只用于每流发送平滑。明文网络与接收服务需先证明能稳定承载当前上限。要在现场测更大预算，先验证更高 lane 数或新的每流速率支持，并按 TCP、CRC、重试、持久化和身份语义逐阶段验收。最终软件近 100G 阶段需要同方向上的专线 raw、持续读、持久写均满足门槛，才有条件以至少 60 s 有效负载和双方向重复样本验证整任务。100 Gbps 是线速，现场的应用有效速率验收值按协议开销和线路配额固定；报告分别列出线路速率、DATA 有效速率与整任务有效速率。

实盘 pwrite、双向证书验证和本页组合命令仍需在目标现场完成小样本与权限确认。R770 四流 TLS 收据是 token 加已验证的控制与数据 TLS。广州星光需现场核验正式网关、可信身份映射、站点 mTLS 证书、授权目录挂载与 UID/GID、配额及跨中心授权。受管路径默认单流，四流需按部署条件在双方显式启用。[星光部署手册](STARLIGHT_RUNBOOK.md)。R770 历史现场试用的冻结配置和口径见[R770 现场试用手册](R770_FIELD_TRIAL_RUNBOOK.md)。
