# 星光受管四流本机实现

固定输入 `372b331c5bb2ff2cfa6983f37d25cfff93d04482`。R770-1 独占写入。18:20:05 连续预检遇到 Beta 校准的直连 TCP，启动前向及 TLS 均止于发载前。空闲窗口释放后优先执行前向准入和独立 TLS 基线。

依据[批次授权和连接所有权设计](2026-12-07-r770-starlight-managed-multilane-design.md)，在站点 V3 服务、CLI、星光部署配置接入显式四流。默认单流。每条控制及 DATA 连接使用现有双向 TLS 与独立 proof。受管四流强制经过 V3 动态批次授权，加入、发布和 DRAIN 查验当前目录身份和授权，失败 lane 释放其控制线程后才允许接管。保留 V3 协议格式、授权目录、恢复记录、校验和通用非受管路径。预估改动在 `src/config/tree_transfer_options.cpp`、`src/protocol/control`、`src/core/io/persistent_directory_batch.cpp` 及相关头文件、`tools/site`、`tools/starlight` 与本机测试。范围覆盖实验 opt-in，本轮产品默认与硬件参数沿用当前值。

验收覆盖真实回环四流 mTLS 上传与下载、独立 SHA、站点 CLI 和星光任务摘要、原单流、目录授权边界与恢复。先跑受管 workflow 和批次单元测试，再跑站点、星光、TLS 与通用 lane 恢复 CTest。提交推送后两端按固定版本构建比对。在跨机数据与恢复验收之前，四流只按本机数据报告。

前向准入完成后，独立 TLS 首轮的空载隔离记录捕获额外流量，运行未发载。输入 9c252d6，保留原始目录。受影响文件为大页 runner、headroom 运行登记和 annual node 尺寸登记。为 TLS 分配一次独立重启收据，保留原验收口径、隔离检查、四流与三个双向样本。执行现有 runner 门禁、两端同配置构建与哈希复核。
