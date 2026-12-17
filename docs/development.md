# 开发、测试与发布

## 环境

- Windows x64
- Visual Studio 2022 Build Tools 与 CMake 3.20+
- Node.js 22 与 npm
- Python 3.9+
- 构建安装程序时需要 NSIS

## 客户端与测试

```powershell
npm install
npm run build:client
npm run test:client
npm run test:examples
```

客户端只通过 Agent HTTP 工作，不再构建 `.node`、C ABI DLL 或 Python 原生扩展。

Web 示例同时覆盖直接双击的 `file://`、localhost、远程 HTTP 与 HTTPS 页面模型。Agent 对这些调用方使用开放的 loopback API，不按 Host/Origin 授权；浏览器自身的 Local Network Access 决定仍需在目标浏览器中验证。

Python 测试与 wheel：

```powershell
$env:PYTHONPATH = "python/src"
py -m pytest python/tests
py -m build --wheel
py scripts/validate-python-wheel.py dist/tdx_ths_linker-*-py3-none-win_amd64.whl release/agent/onclaw-tdx-ths-agent.exe
```

## Agent 安装程序

开发构建：

```powershell
$env:ONCLAW_TDX_THS_RELEASE_UNSIGNED = "1"
npm run release:agent
```

输出：

```text
release/agent/onclaw-tdx-ths-agent.exe
release/agent/onclaw-tdx-ths-setup-win-x64.exe
release/agent/SHA256SUMS.txt
```

正式发布时应配置签名工具、证书与密码。安装程序将 Agent 安装到用户目录、注册自定义协议并写入卸载信息。

## npm 与 PyPI 内嵌制品

构建发布包前，将同一次 Agent 构建产生的裸 Agent 和校验清单复制到：

```text
packages/client/agent/win-x64/onclaw-tdx-ths-agent.exe
packages/client/agent/win-x64/SHA256SUMS.txt
python/src/tdx_ths_linker/agent/win-x64/onclaw-tdx-ths-agent.exe
python/src/tdx_ths_linker/agent/win-x64/SHA256SUMS.txt
```

`npm pack` 后运行 `npm run test:package`，确认裸 Agent 存在、安装程序不存在且旧原生运行时文件不存在。

## 发布

`v*` tag 触发工作流：

1. 校验 npm、lockfile、CMake、Agent 与 CLI 元数据。
2. 在 Windows 构建唯一裸 Agent和包含它的注册安装程序。
3. 把裸 Agent 注入 npm 与 PyPI wheel，并执行客户端、示例和包内容测试。
4. 发布 npm 与 PyPI。
5. 只将带注册能力的安装包、校验清单和 Web 示例 HTML 部署到网页下载 Release。

云端步骤不重新构建 Agent；npm、PyPI 与 Web 安装包包含同一次构建的 Agent 字节。

## 真实联动验收

涉及扫描、生命周期或写入路径时，在正式替换 canonical Agent 前还应使用已打开的
TDX 与 THS 完成以下人工验收：

1. 连续联动至少 10 分钟，确认稳定小范围读取且 `lastScanAt` 不周期增长。
2. 打开代码管理等附属窗口，确认 THS 窗口选择不会误投递；命令必须由读回进入
   `confirmed`，不能只依据 `accepted`。
3. 停止客户端请求并等待共享 10 分钟活跃期限结束进入 `warm`，确认此后仍约每 10 秒低频读取；在任意目标端手工切换代码，确认最迟一个低频周期内被发现，并使双端恢复为约 300 ms 高频读取。
4. 在高频与低频阶段分别连续设置 TDX/THS，确认设置请求会立即唤醒、最新尾值不会被
   旧 generation 完成动作清除，且命令必须由读回进入 `confirmed`。
5. 分别重启 TDX、THS，验证 PID/创建时间变化会关闭旧读写句柄、重新发现地址并恢复
   联动；制造一次无效缓存地址或签名读取失败时，应先即时重读、刷新读句柄。若完整解析仍失败，必须关闭该端读 session，并在 4–60 秒退避后重新搜索进程、枚举模块和打开句柄，而不是只对旧模块状态反复全扫；即使 PID 未变化也应发生完整重新发现，且单端恢复期间另一端和写队列必须继续工作。
   另需选择一个 THS 内部表示为 `0dddddd` 的板块代码（当前已验证 `0881283`），确认状态对外归一化为六位 `881283`，并确认非零前导的七位串不会被误截断。
6. 建立一个只发送部分 HTTP 头的 loopback 连接并保持不动，确认其在内部接收期限后被关闭，随后 `/v1/health` 与 `/v1/state` 无需重启即可正常响应。
7. 记录 THS 版本、窗口类名/标题、命令阶段和 Win32 错误；确认 THS 写句柄能够复用，
   失败恢复最多重试一次，并恢复测试前的股票代码。
