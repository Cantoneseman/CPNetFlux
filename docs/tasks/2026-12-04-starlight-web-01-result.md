# STARLIGHT-WEB-01 · 第一阶段结果
日期：2026-12-04。前端实现与浏览器夹具验收完成；真实 V3 接口联调留给后端第二阶段。

## 版本、写入与范围
权威根 /home/Su/projects/CPNetFlux；起点 da462b37cd21b9a74cd6b45e0f9864345623870b；
沿用 codex/V3-GRIDFTP-OPTIMIZED-RERUN-01；origin=git@github.com:Cantoneseman/CPNetFlux.git。
唯一写入者为本前端聊天，无子代理、无新 worktree。两份历史未跟踪 worker-state 文档保留。
修改仅 web/starlight 与本阶段任务文档；没有修改 native Qt、agent、核心、系统网络或正式服务。
范围/非目标/回滚见同名任务记录。只支持授权存储与受管端点之间的目录传输，不支持浏览器上传本机文件。

## 交付
- cpnetflux-transfer.js：可嵌入 Shadow DOM Web Component，复用 Qt 的来源/目标→核对→创建→列表/详情流程。
- api.js：可配置同源 HTTP v1，options/create/list/get/cancel；Idempotency-Key、15秒超时、同源身份、结构检查、错误码与文本转义。
- contract.json：临时 v1 快照与请求字段集中索引；未改变 HANDOFF v1 语义。
- mock.js：显式 mode=mock 的独立 fixture，按场景隔离 sessionStorage；页面始终标注模拟数据，真实模式不回退。
- index.html/preview.js/preview.css：外层星光数据管理嵌入布局示意与预览选择器，不是星光官方页面或权限实现。
- styles.js：浅色蓝白、响应式表单、列表、详情、空态、错误、未知进度与焦点样式。
- preview_server.py：Python 标准库静态服务器，只监听127.0.0.1；/api 请求明确503，无真实数据 API。
- 无第三方运行依赖/CDN，无打包产物、凭据、payload。Node/Playwright只用于测试。

## 真实适配入口与后端交接
生产挂载：
```html
<script type="module" src="/components/cpnetflux/cpnetflux-transfer.js"></script>
<cpnetflux-transfer api-base="/api/cpnetflux/v1"></cpnetflux-transfer>
```
API 调用唯一入口 web/starlight/api.js。前端默认 real。后端需在同源提供 HANDOFF v1 的 GET options、
GET/POST transfers、GET transfers/{id}、POST transfers/{id}/cancel，并承担身份、CSRF/网关、授权 root、
路径/符号链接约束、任务归属、幂等、V3 进程终态与校验结果映射；浏览器不持有站点密钥。
后端真实联调 URL 为 http://127.0.0.1:18765/?mode=real ，但当前静态服务器在该前缀只返回503；
第二阶段应使用后端同源服务器/反向代理承载页面，不能把当前fixture结果当作真实V3验证。

null 字节/校验保持未知，百分比仅从服务字节数展示；100%不代表成功。
cancel 先请求，再 cancelling，只有后端返回 cancelled 才确认；能力为false禁用。
恢复与自动重试无合同，未提供按钮。创建回执丢失或畸形时保留同一次请求/key让用户核对；未确认草稿仅在组件内存，
刷新会丢失该草稿，因此README明确要求先核对，后端幂等仍为最终依据。
401/403轮询失败清除任务快照，不保留越权详情。关闭页面不发cancel。

## 预览与证据
R770-1：
```bash
cd /home/Su/projects/CPNetFlux
python3 web/starlight/preview_server.py --port 8765
```
Windows：
```powershell
ssh -N -o ExitOnForwardFailure=yes -L 127.0.0.1:18765:127.0.0.1:8765 r770-1
```
已在这台 Windows 的实际已安装 Google Chrome 中打开 http://127.0.0.1:18765/?mode=mock 。
viewport 1440×900；另验1024×768与390×844；未使用noVNC/Qt/历史深圳主机。
本机 artifact：C:/Users/12563/.codex/visualizations/2026/10/12/01a12fd5-7f76-72a0-886a-274b0159ee7c/starlight-2026-12-04。
包含01-empty、02-form-review、03-running、04-cancelling、05-cancelled、05b-completed、06-failure、
07-unknown、08-denied、08b-no-locations、09-real-unavailable、10-http-ambiguous-create、11-http-fixture-unknown、
12-form-* 实际截图及 browser-results.json；截图全页可能高于viewport尺寸。
浏览器测试使用明确模拟或拦截 HTTP fixture，**本阶段没有实际V3传输，没有星光官方权限接入**。

## 测试命令与结果
```bash
node --test web/starlight/tests/*.test.mjs
node --check web/starlight/cpnetflux-transfer.js
node --check web/starlight/tests/browser-test.mjs
python3 -B -c "import ast,pathlib; ast.parse(pathlib.Path('web/starlight/preview_server.py').read_text())"
```
16/16 Node测试通过，JS/Python语法通过。纯新增静态Web与脚本，无C++/CMake文件改动，按相关脚本门禁验收，
未把历史全套CTest当作本轮结果，也未重跑无关核心/性能套件。

Windows浏览器门禁：
从权威目录复制 tests/browser-test.mjs 至 artifact目录，设置 PLAYWRIGHT_MODULE、CHROME_BIN、
PREVIEW_URL、ARTIFACT_DIR 后用node运行（完整命令见README）。
12组交互/检查通过：空态/路径/确认/创建/进度/取消/刷新；成功与校验；目标冲突；未知进度；无权限；
无授权位置；不支持取消；真实服务不可用不回退；HTTP前缀/请求体/回执丢失同key重放/转义/取消；
权限失效清快照；轮询不重建编辑表单与保留焦点；三分辨率无横向溢出。pageErrors=[]。
首次浏览器HTTP夹具失败揭露fetch接收者绑定问题（Illegal invocation），修正为闭包调用后实际发出options/transfers并全量重跑通过。

## 回滚与后续
保留现有修改后只revert本次提交，不reset/clean。
第二阶段开发先接同源v1，固定提交同步R770-2后按AGENTS做真实小目录/哈希/取消/权限与错误验证；
当前网页与适配器可直接复用。星光网关/身份/部署参数仍待广州确认。
前端提交与远端SHA回读后停止R770-1写入，把唯一写入权交回总指挥切换开发。预览只读静态服务与SSH隧道保持运行，供复核。
