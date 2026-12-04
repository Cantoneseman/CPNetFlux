# STARLIGHT-WEB-01 · 前端第一阶段
2026-12-04；唯一写入者：CPNetFlux 桌面端聊天。权威根 /home/Su/projects/CPNetFlux。
输入 HEAD da462b37cd21b9a74cd6b45e0f9864345623870b，沿用 codex/V3-GRIDFTP-OPTIMIZED-RERUN-01。
保留两份未跟踪 worker-state 历史文档。遵循 experiments/CPNetFlux/2026-12-04-starlight-integration/HANDOFF.md v1。

## 范围
可嵌入 Web Component：授权位置、相对目录表单、确认、任务列表/详情、后端进度、取消、刷新/轮询、权限与错误/空态。
真实适配器使用可配置同源 /api/cpnetflux/v1；开发模拟器必须显式选择、持续标注，与真实数据隔离。
先启动可交互预览，通过 SSH 回环转发到 Windows 本地浏览器；提供截图、分辨率和交互证据。

## 非目标
不改 native Qt、agent、V3 核心、星光官方权限、站点密钥、系统网络或生产服务。
不做本机文件上传、单文件、恢复/自动重试、RDMA 或性能实验；不把模拟数据称为真实传输。
不启动其他聊天或子代理；后端本阶段只读，不写权威根。

## 接口
options / transfers / transfers/{id} / transfers/{id}/cancel；Idempotency-Key 创建。
null 进度/校验保持未知；取消区分请求中、cancelling、cancelled；只按 capability 和状态启用。
创建回执不明时保留同一 key 和请求，明确核对后重放；不自动创建重复任务。

## 拟编辑文件
web/starlight/{index.html,preview.js,preview.css,cpnetflux-transfer.js,styles.js,api.js,mock.js,contract.json,preview_server.py,README.md}
web/starlight/tests/{api.test.mjs,mock.test.mjs,browser-test.mjs}
web/starlight/package.json
docs/tasks/2026-12-04-starlight-web-01.md 与 -result.md
必要的独立脚本门禁，不改根 CMake 或运行时。

## 验收
node --test web/starlight/tests/*.test.mjs：接口、幂等、路径、空/未知、取消语义、错误和数据隔离。
Windows 真浏览器打开回环 URL；覆盖初始/提交/进行中、详情/进度、失败/取消、空态/无权限、真实模式不可用。
检查 1440×900、1024×768 和 390×844，键盘/焦点/错误提示、不溢出。
preview_server.py 仅绑定127.0.0.1，不向公网公开；静态资源零外部依赖。
明确文件提交、推送、远端SHA回读，最终停止 R770-1 写入交接后端。

## 回滚
保留当前修改后仅 revert 本次明确提交。不 reset/clean，不删除无关实验或用户项目。
