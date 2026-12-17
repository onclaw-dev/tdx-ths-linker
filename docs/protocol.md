# 本地 Agent 协议 v1

Windows Agent 只监听 `127.0.0.1:17654`。它是当前 Windows 用户会话内开放的本机服务：任何能够访问该 loopback 地址的网页或进程都可调用读写接口，Agent 不使用 `Host` 或 `Origin` 作为授权依据。

## 浏览器唤醒

网页必须在真实用户操作中打开：

```text
onclaw-tdx-ths://activate?v=1&origin=<网页Origin>
```

自定义协议只负责启动或复用单实例 Agent。`origin` 是协议 v1 的兼容参数，可省略；Agent 检查 URI 结构和版本后忽略其值，因此 `file://` 页面传入的 `null` 也有效。未知参数、重复参数、错误版本和超长 URI 仍会被拒绝。

客户端随后轮询 `GET /v1/health`。兼容字段 `writeAuthorized` 对所有调用方固定为 `true`。当前协议不包含 nonce、session claim、bearer token 或 Origin 授权集合。

## 接口

| 方法 | 路径 | 访问要求 | 用途 |
| --- | --- | --- | --- |
| `GET` | `/v1/health` | 无 | 查询协议和 Agent 版本；兼容字段 `writeAuthorized` 固定为 `true` |
| `GET` | `/v1/state` | 无 | 读取 runtime 的最新状态快照 |
| `GET` | `/v1/command-status?clientId=...&requestId=...` | 无 | 查询指定命令的派发与读回确认结果 |
| `POST` | `/v1/initialize` | 无 | 幂等初始化 runtime |
| `POST` | `/v1/set-code` | 无调用方授权；校验正文参数 | 提交六位股票代码 |

### 设置代码

```json
{
  "target": "tdx",
  "code": "600825",
  "clientId": "web-稳定调用方标识",
  "requestId": "request-单次请求标识"
}
```

`clientId` 和 `requestId` 只用于归属、幂等和调度，不是认证凭据。相同 `(clientId, requestId)` 的重复请求不会重复执行。

TDX 与 THS 各自使用 300 ms 最终值合并窗口：第一个请求打开窗口但不立即调用原生设置，窗口内始终只保留最新 generation；窗口到期后只派发一次最终代码，被替换的请求进入 `superseded`。响应状态包括：

- `accepted`：首个请求已打开合并窗口，等待窗口到期；
- `coalesced`：请求已替换当前窗口的待派发最终值；
- `duplicate`：相同调用方和请求标识已经接收过。

上述状态只描述入队，不表示桌面软件已经切换。Agent 另行跟踪 `queued`、
`dispatching`、`dispatched`、`confirmed`、`failed`、`timed_out`、
`superseded`，并保留最近 256 条结果。派发后最多等待 10 秒，只有目标端读回等于
请求代码时才进入 `confirmed`。`/v1/state` 的 `lastCommand` 与命令查询结果包含
阶段、时间戳、错误信息和可用的 Win32 错误码；后续读取成功不会抹除命令失败。

### 状态与活跃度

状态包含兼容字段 `active`、`lastActivityAt`、`activityState`、`stateGeneration`、
`stale`、`refreshedAt`。`active=true` 或 `activityState=hot` 表示共享 10 分钟活跃期限仍有效，TDX 与 THS 均按
300 ms 高频读取；`activityState=warm` 表示 Agent 已初始化并按 10 s 周期持续低频
读取。低频轮询永不因活跃期限结束而停止。状态读取、`/v1/health` 和无效请求不会
续期；任意目标代码变化、从不可读恢复以及消费非空待设置代码都会重置双端共享的 10 分钟活跃期限。

`lastScanAt` 只在开始实际地址解析时更新。缓存地址或签名读取失败会立即重试一次；再次失败
后验证 PID 与进程创建时间并刷新读句柄，同一进程先重新解析地址，进程变化则重新发现。若完整解析仍无法读取模块内存或找不到有效地址，会关闭该端完整读 session，并按 4–60 s 退避重新搜索进程、枚举模块和打开句柄；即使 PID 未变化也不复用旧模块状态，且不会阻塞另一端或随 300 ms 轮询反复全扫描。整体 `ready` 要求 TDX/THS 两端均
可靠，单端可用为 `degraded`，两端均不可用为 `unavailable`。

THS 某些板块代码在内部读取缓冲区中表示为 `0dddddd`，例如 `881283` 表示为 `0881283`。Agent 仅对 THS 读取移除这一位前导 `0`；其他七位数字串、TDX 七位数字串以及非六位公共设置参数仍会被拒绝。

## 安全约束

- Agent 仅绑定 IPv4 loopback `127.0.0.1:17654`，不绑定局域网或公网地址。
- 已接受连接使用有限的接收和发送期限；不完整请求或不读取响应的客户端到期后会被关闭，后续请求无需重启 Agent。
- 任意 `Host`、任意浏览器 `Origin`（包括 `null`）以及无 Origin 请求按相同协议处理；这意味着任意获浏览器许可访问 loopback 的网页都可读写本服务。
- 浏览器响应使用无凭据的 `Access-Control-Allow-Origin: *`，并允许所需方法、`Content-Type` 与 private-network 预检；API 不启用 Cookie 或 HTTP 认证。
- 浏览器仍可独立拒绝 Local Network Access；该权限不由 Agent 或 HTML 绕过。
- 响应禁用缓存，请求头和正文存在大小限制；target、六位 ASCII 代码、`clientId`、`requestId`、许可确认和原生操作校验保持不变。
- THS 写入使用进程内存命令路径，必须针对目标 THS 版本单独验证。
- THS 命令的远程 payload 地址按尝试隔离且不复用；成功消息也经过短暂有界延迟后清理，避免接收方异步消费期间发生提前释放。

当前 `1168` 消息兼容路径已在 THS 9.40.10.88 上完成真实切换与恢复验证。窗口选择
只接受目标 PID 下唯一的可见、无 owner、非 toolwindow 且具有类名和标题的顶层窗口；
零个或多个候选都会明确失败，不会退回到“第一个可见窗口”。

## 版本策略

当前协议版本为 `1`。客户端必须检查 `/v1/health` 的 `protocolVersion`。
