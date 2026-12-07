# 星光受管多流的批次授权与连接所有权

## 现有入口

- 星光适配器 `tools/starlight/cpnetflux_starlight.py` 的 `plan` 按 `(tenant, subject)` 检查源和目标位置，任务归属和幂等键以相同主体为作用域。站点 CLI `tools/site/cpnetflux_site.py::runtime_command` 将已配置站点、授权别名、本地目录、证书和服务端 SPKI pin 传给 V3。用户请求没有选择任意远端路径、端口或证书的入口。
- `src/config/tree_transfer_options.cpp` 当前受管客户端只接受一条连接和单链路 TCP。`src/core/io/tree_transfer_client.cpp` 已在每条控制连接的 EPSV 和 DATA 建连阶段分别处理站点绑定材料，并限制 DATA 端口范围。
- `src/protocol/control/control_server.cpp` 在 XDIR 为当前 TLS 对端 SPKI、方向和完整别名查找 grant。现有动态批次注册键包含监听实例、对端 SPKI、方向、别名和批次 ID。它校验 grant revision 和部分批次参数，上传发布前重新检查站点授权。`PersistentDirectoryBatch` 用 channel 状态与 control FD 束缚加入和释放。

## 四流设计

1. 由受控站点执行器为一个授权任务生成一次随机 V3 batch ID。星光仍按平台主体校验任务归属、源和目标位置。仅由部署配置决定受管任务可分配的连接数。先按 1 或 4 条 TCP 连接验收。
2. 复用现有 V3 批次注册表。首个合格 channel 所在的站点和授权作用域固定该批次的身份。注册项保存 grant revision、解析后的受控目录身份、方向和覆盖策略，以及总 channel 数、window、上传文件数、chunk、校验格式、压缩和 DATA 选项。后续 channel 逐项比对。用节点已授权根的目录描述符或等效稳定标识约束解析与发布。注册和加入在同一状态锁下决定。
3. 每条 lane 的独立控制 mTLS 先验证对端站点身份和 grant，再以当前控制连接生成的单次绑定材料校验数据 mTLS。绑定成功后，批次状态记录 `(channel_index, owner_generation)`，由该轮控制和数据连接持有。新一代所有者仅在上一代按恢复规则退出后接管。拆除、关闭和租约回收只作用于当前代。受管路径的重复加入由注册层判定，避免重复 channel 影响仍在运行的已授权任务。
4. 恢复保持已有批次、manifest、CRC32C 和工作租约语义。新连接按当前 grant 重新授权，再以批次身份和已确认 checkpoint 继续。DRAIN 与发布使用同一批次授权快照，再核对实时 grant。grants 失效时，停止新租约与未确认发布，依现有终止路径回收该批次拥有的连接。适配器等受控进程的 V3 摘要确认后才标记任务完成。
5. 预估改动集中在站点 CLI、客户端选项与 `tree_transfer_client.cpp`，以及 `control_server.cpp` 和 `persistent_directory_batch.cpp` 的批次加入与所有者生命周期。星光 API 仍使用服务端选定的能力与已授权别名。实施窗口在通用四流验收之后。

## 回环安全回归与晋级用例

- 已有 `cpnetflux_site_binding` 覆盖控制与 DATA 的 mTLS 绑定、独立 proof、目录权限和运行中授权撤销。已有 `cpnetflux_site_v3_pin`、`cpnetflux_site_agent_workflow`、`cpnetflux_starlight_adapter` 分别检查证书 pin、站点执行和任务归属。`cpnetflux_lane_recovery_smoke` 提供通用多流恢复回归。
- 本轮在 `tools/test/run_cpnetflux_site_binding_test.py` 增加同一站点身份发起两个并发受管下载的本机用例。两个授权别名都含 `data.bin`，文件内容不同。每个任务读独立结构化摘要，检查控制和数据 TLS、字节数和完成数，并比较对应文件的全部字节。每个任务使用一条 lane。
- 受管四流实现的新增验收需要真实的四路 mTLS 上传与下载，双向独立 SHA，四路身份、grant 和批次所有权日志，同一个任务重新连接一个 lane 后恢复到已有 checkpoint，终态只确认一次。独立批次并行，以及目录授权、文件落点和 grant 变更时的行为都需要覆盖。在 R770 端到端测试前跑上述本机用例、单流回归及星光进程监管测试。
