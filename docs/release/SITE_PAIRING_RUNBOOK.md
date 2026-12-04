# CPNetFlux 双站点部署与配对

适用于两站各有一台 Linux DTN、各自管理本站权限的部署。深圳可以按下列步骤发起向广州上传。广州发起时调换两站角色。提供目录的一站负责授权。

## 1. 现场参数

| 参数 | 由谁提供 | 作用 |
| --- | --- | --- |
| 本站 agent IPv4 和 TCP 端口 | 本站运维 | 绑定 DTN 实际持有的地址。首版要求同一地址可在本站监听、可由对端访问。 |
| 本站专网 IPv4 和 V3 控制端口 | 本站运维 | V3 在该专网地址监听。发起端用本站专网地址作为源地址。 |
| 本站 V3 被动端口起点 | 本站运维 | 预留起点至起点加 511 的 TCP 端口，软件按数据流需要打开其中的端口。 |
| V3 TLS 服务名 | 本站管理员 | 必须匹配 V3 证书的 DNS SAN，证书同时用于服务端与客户端。 |
| 站点名、方向和目录别名 | 两站管理员 | 发起端使用对端站点 ID 和目录别名。提供目录的一端配置实际路径、方向、覆盖权限和有效期。 |

两端用实际地址核对专网路由、控制与数据端口占用、对端允许访问的防火墙范围，以及授权目录的权限和空间。

~~~sh
ip -4 route get "$PEER_V3_IP" from "$V3_IP"
ss -ltn
df -h /srv/cpnetflux
~~~

管理网络中断时可先离线导入名片，在网络恢复后完成确认。已确认任务连接名片中的专网 V3 地址。

## 2. 安装与初始化

两端使用同一固定版本构建。systemd 样例约定专用账号 cpnetflux、程序目录 /opt/cpnetflux、私有状态目录 /var/lib/cpnetflux-site 和导出根 /srv/cpnetflux。

| 安装位置 | 内容 |
| --- | --- |
| /opt/cpnetflux/bin/ | cpnetflux-gridftp-server、cpnetflux-tree-upload-client、cpnetflux-tree-download-client |
| /opt/cpnetflux/tools/site/cpnetflux_site.py | 站点管理入口，使用 Python 3 和 OpenSSL CLI |
| /etc/systemd/system/ | cpnetflux-site-agent.service 与 cpnetflux-site-v3.service 两个样例 |
| /var/lib/cpnetflux-site/ | cpnetflux 账号持有，目录权限 0700，私钥权限 0600 |
| /srv/cpnetflux/ | 现场准备的专用数据根，实际授权目录须位于该根下 |

以 cpnetflux 账号执行，变量取现场分配值。示例生成用于验证的站点证书。实际证书有效期由站点按运维要求设置。

~~~sh
umask 077
SITE=/var/lib/cpnetflux-site
BIN=/opt/cpnetflux/bin
CLI=/opt/cpnetflux/tools/site/cpnetflux_site.py
site() { python3 "$CLI" --state-dir "$SITE" "$@"; }

openssl req -x509 -newkey ec -pkeyopt ec_paramgen_curve:P-256 -noenc \
  -days 90 -subj "/CN=$TLS_NAME" -addext "subjectAltName=DNS:$TLS_NAME" \
  -addext "extendedKeyUsage=serverAuth,clientAuth" \
  -addext 'basicConstraints=critical,CA:FALSE' \
  -keyout "$SITE/v3.key" -out "$SITE/v3.crt"

site init --name "$SITE_NAME" --agent-ip "$AGENT_IP" --agent-port "$AGENT_PORT" \
  --v3-ip "$V3_IP" --v3-port "$V3_PORT" --data-port-base "$DATA_PORT_BASE" \
  --tls-name "$TLS_NAME" --v3-certificate "$SITE/v3.crt"
site export-card "$SITE/site-card.json"
~~~

## 3. 双向配对、授权和启动

1. 双方交换名片，通过已知电话、独立管理渠道或当面核对对端 agent 的 64 位 SHA-256 公钥指纹。两端各自导入。
2. 两端启动 agent，任一侧发起确认。双方查询均应得到 confirmed。管理服务可由管理员启动样例 unit，或以专用账号在独立终端执行下列前台命令。
3. 提供目录的一方分别批准上传与下载。示例的上传许可默认禁止覆盖。
4. 两端启动 V3。新增对端证书需要重新启动 V3 以加载。对现有对端修改目录授权或撤销由 V3 运行时读取。

~~~sh
site import-card /path/to/peer-card.json --fingerprint "$PEER_AGENT_FINGERPRINT"
# 由管理员执行 systemctl enable --now cpnetflux-site-agent.service
# 或在独立终端以前台运行
site serve
~~~

~~~sh
site confirm-peer "$PEER_SITE_ID"
site list-peers
site grant "$PEER_SITE_ID" --direction upload --alias inbox \
  --root /srv/cpnetflux/inbox --valid-for 86400
site grant "$PEER_SITE_ID" --direction download --alias results \
  --root /srv/cpnetflux/results --valid-for 86400

# 由管理员执行 systemctl enable --now cpnetflux-site-v3.service
# 或在独立终端以前台运行
site start-v3 --bin-dir "$BIN" --v3-key "$SITE/v3.key" --root /srv/cpnetflux
~~~

## 4. 首次传输

发起方核对 resolve-peer 给出的本站 bind、对端 IPv4、控制端口、证书指纹和被动端口范围。首测发送包含一个已知 1 MiB 文件的独立目录，在两端用 sha256sum 核对内容。再检查反向传输、未授权别名和撤销后的拒绝行为。

~~~sh
site resolve-peer "$PEER_SITE_ID"
site transfer "$PEER_SITE_ID" --direction upload --alias inbox \
  --local-dir /path/to/smoke-source --bin-dir "$BIN" --v3-key "$SITE/v3.key"
site transfer "$PEER_SITE_ID" --direction download --alias results \
  --local-dir /path/to/smoke-dest --bin-dir "$BIN" --v3-key "$SITE/v3.key"
~~~

需要恢复时，在原任务命令加 --resume，保留原目录及 checkpoint。恢复重新检查对端身份、当前授权和已有文件身份。

| 现象 | 核对项 |
| --- | --- |
| 名片导入失败 | 指纹、两站时钟、名片版本和证书有效期。 |
| agent 确认失败 | 双方导入状态、名称与地址、管理端口和名片版本。 |
| V3 控制连接失败 | 专网路由、控制端口、服务名、已加载证书及撤销状态。部分控制拒绝目前显示 unexpected control greeting。 |
| 目录拒绝 | 接收请求的一站是否授予所需方向、别名和有效期，授权路径是否处于数据根下。 |
| 数据连接失败 | 被动端口窗口、防火墙、专网源地址。每条数据连接都须通过 TLS 和本次连接的一次性凭据验证。 |
| 写入终态失败 | 接收目录的空间、权限、已有目标和 checkpoint。 |

## 5. 更新与撤销

名片从签发日起有效 30 天。续期前协调两站维护窗口，保留当前名片和证书，等待在途任务结束。新证书沿用当前公钥。agent 证书由 CPNetFlux 用现有 agent 密钥重签。V3 续签证书需匹配现有 TLS 服务名，并能同时用于服务端和客户端认证。

~~~sh
# 只续名片
site renew-card

# 重签 agent 证书，可同时迁移到已准备好的本站地址
site renew-card --agent-ip "$NEW_AGENT_IP" --agent-port "$NEW_AGENT_PORT"
# 地址和端口都不变时可显式重签
site renew-card --refresh-agent-cert

# 更新本站 V3 证书，证书对应原 v3.key
site renew-card --v3-certificate /path/to/renewed-v3.crt

# 按本次需要选择上面的命令，也可将所需选项合并到一次调用。
site export-card /path/to/site-card-new.json
~~~

1. 将新版名片交给所有已配对站点，并用原 agent 指纹导入。对端导入后处于待确认，涉及该站点的既有授权在重确认后按原有效期恢复。
2. agent 地址或端口有变化时重启该站 agent。仅更新证书时，已运行的新版 agent 在下一次握手读取新证书。两端各查看 `site list-peers`，通过与每个对端的 `site confirm-peer` 完成确认。
3. V3 证书或 V3 监听地址、端口有变化时，重启受影响的 V3 服务。本站服务加载本地证书和端点，对端服务加载新的受信 V3 证书。检查 `site resolve-peer`，用 1 MiB 文件和独立 SHA-256 复验。
4. 需要恢复旧端点时，在本站生成**更高版本**的名片并重新交换。可在旧 V3 证书仍有效时将它重新作为 `--v3-certificate` 传入。导入端仍会拒绝旧版本。

`site revoke-peer` 持久化撤销及清空目录授权。新会话和重连按当前策略检查。进行中的数据流定期复核，上传发布前再检查授权。

## 6. 密钥更换与撤销后重配

证书到期且公钥仍可信时，按第 5 节续签。需要更换公钥时，安排双方维护窗口，停止受影响的 V3 服务并检查在途任务。怀疑密钥泄露时，先通知对端撤销该站点，在可信主机上准备新密钥。

更换方准备匹配本站 TLS 服务名的新 V3 证书和私钥，私钥文件由服务账号持有，权限为 0600。以下示例一次更换两套密钥。

~~~sh
site rotate-keys --agent --v3-certificate "$NEW_V3_CERT" --v3-key "$NEW_V3_KEY"
site export-card /path/to/site-card-rotated.json
~~~

`--agent` 可单独更换 agent 密钥。也可只传 V3 证书与私钥更换 V3 密钥。命令输出新版本和两套 SHA-256 公钥指纹。本站对仍在使用的对端重新确认并审批目录权限。

对端管理员通过独立可信渠道核对两套新指纹，再执行以下命令。

~~~sh
site revoke-peer "$PEER_SITE_ID"
site repair-peer "$PEER_SITE_ID" /path/to/peer-card-rotated.json \
  --fingerprint "$PEER_AGENT_FINGERPRINT" --v3-fingerprint "$PEER_V3_FINGERPRINT"
site confirm-peer "$PEER_SITE_ID"
site list-peers
~~~

重配要求原站点 ID、原节点 ID 和高于本地已接受版本的名片。仅恢复误撤销且密钥仍可信时，由对端先用 `renew-card` 生成新版本，随后走相同的核对和重配流程。双方均撤销时，先分别完成重配导入，再由一端发起确认。确认完成后，两站分别按方向和目录重新授权。

重启 V3 加载新信任。V3 密钥变更时更新启动配置与传输命令中的 `--v3-key` 路径。用新测试目录做双向小文件和 SHA-256 验证。验收后，按本站凭据保管流程处置旧 V3 私钥及命令输出的 `previous_agent_key`。该字段是旧文件名，处置前核对当前密钥引用。
