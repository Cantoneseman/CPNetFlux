# CPNetFlux 双站点配对与受管传输结果

验收日期为 2026-12-02。输入版本为 97648ed8d584c0966b05a2f9b416b58aaf6b298e。各阶段均在 R770-1 提交，推送到 codex/V3-GRIDFTP-OPTIMIZED-RERUN-01 并回读。

| 阶段 | 固定提交与结果 |
| --- | --- |
| 设计和实施计划 | e3616a55129d94d3090cc19d5a46d105507593e7，先固定配对模型、状态、准入不变量、范围和验收，再实现。 |
| A 名片和本地信任 | 695464c，签名、独立指纹导入、幂等、状态权限，拒绝错误指纹、篡改、过期、回退和版本冲突。 |
| B 常驻 agent | fadf63e，双方真实双向 TLS 确认，分别管理目录权限，支持重启和撤销。 |
| C 受管 V3 | 9256bd8 加入对端公钥校验，1419eae 加入一次性数据连接凭据，0899423ec6bbb934455455206cbf31a2379a2dcf 将 V3 目录授权与站点状态接通。 |
| D 双机和运维交付 | R1/R2 固定 0899423ec6bbb934455455206cbf31a2379a2dcf 构建，三份运行程序 SHA-256 一致，通过 R770 双机功能验收，提供部署手册和两个 systemd 样例。 |

## 构建与回归

两端使用以下配置，定向 CTest 均为 7/7。覆盖真实配对、上传、下载、重复下载恢复、允许和禁止覆盖、目录越界、数据凭据错配与重放，以及撤销后关闭正在等数据的连接。旧模式回归包括控制 mTLS、数据 TLS 和控制端元数据。

~~~sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo \
  -DCPNETFLUX_BUILD_TESTS=ON -DCPNETFLUX_BUILD_DESKTOP=OFF \
  -DCPNETFLUX_ENABLE_CROSS_DOMAIN_TESTS=OFF -DCPNETFLUX_ENABLE_IO_URING=ON \
  -DCPNETFLUX_ENABLE_ISAL=ON -DCPNETFLUX_ENABLE_RDMA=ON -DCPNETFLUX_ENABLE_TLS=ON
cmake --build build --target cpnetflux-gridftp-server cpnetflux-tree-download-client \
  cpnetflux-tree-upload-client -j 4
ctest --test-dir build -R 'cpnetflux_site|cpnetflux_gridftp_control_mtls_smoke|cpnetflux_gridftp_data_tls_smoke|cpnetflux_gridftp_control_metadata_smoke' --output-on-failure
sha256sum build/cpnetflux-gridftp-server build/cpnetflux-tree-upload-client \
  build/cpnetflux-tree-download-client
systemd-analyze verify packaging/cpnetflux-site-agent.service packaging/cpnetflux-site-v3.service
~~~

| 二进制 | R1/R2 共同 SHA-256 |
| --- | --- |
| cpnetflux-gridftp-server | e1475a457142c4f4f34854747de29034696f3ffd31cc44b478b405f67486fbca |
| cpnetflux-tree-upload-client | 8777540d704a365b63da77fc70fbaca163e2ac98aa9ec561e9f7251b49993176 |
| cpnetflux-tree-download-client | 66614655ca2f8442759d9d304c0c731e72e8b85f458ba668ea524ed0e315085f |

两端构建缺少可选的 zstd 和 lz4。初次覆盖用例暴露了已有 V3 checkpoint 会阻止同路径覆盖。修复后，受管上传在有授权且持有目标路径的独占权时允许替换已有已提交 checkpoint，正常的禁止覆盖行为经过复验。两个 systemd 文件通过静态检查，安装和启动待现场验收。

## R770 双机功能验收

两台主机从空状态分别初始化，交换签名名片并导入校验。R1 agent 发起确认后两边均能使用站点 ID 解析对端。正反路由均通过 eno17095np0。客户端显式使用本站专网地址 192.168.100.1 或 192.168.100.2 作为 bind。agent 和 V3 分别在专网地址监听 55470 和 55471，配置被动池为 55550–56061。验收前检查端口空闲。瞬时数据 socket 和 NIC 计数未单独采样。

每端创建一个 1 MiB 输入文件。两端各自授予 upload/inbox 和 download/results，使用 site transfer 执行。

| 检查 | 结果 |
| --- | --- |
| R1 上传至 R2，再从 R2 下载回独立目录 | V3 终态均通过。三处 SHA-256 一致，为 8f7a251441c7b4bf9af3ad94102d342739d2a135b12107157dc8547abdb8c96e。 |
| R2 上传至 R1，再从 R1 下载回独立目录 | V3 终态均通过。三处 SHA-256 一致，为 4e6b383b135701d694c7aa7bd7ad9886145229e25acd2348e012089f9713b0b0。 |
| 两端在原目标重复执行下载恢复 | 终态均通过，已传输数据字节均为 0。 |
| 两端访问未经授权的目录别名 | 均拒绝，数据传输与已传字节均为 0。 |
| R2 撤销 R1，R1 再发起 | 控制连接拒绝，已传字节为 0。 |
| 清理 | 试验进程已结束，试验端口及两端 /dev/shm/cpnetflux-site-20261202 已清理，2121 生产监听保留。 |

## 发布边界

R770 双机小文件功能验收通过。当前版本为 IPv4/V3 TCP，使用明确绑定的专网地址。双机用例每任务使用单数据流，下载恢复以已完成并通过校验的任务复跑。深圳与广州的真实端点、防火墙、跨站中断恢复、撤销与发布的竞争边界、证书和 agent 地址轮换均需继续验收。运维手册位于 docs/release/SITE_PAIRING_RUNBOOK.md。
