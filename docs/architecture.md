# 架构与发布产物

## 单一运行时

Windows Agent 是唯一允许访问 TDX/THS 进程的公共运行时。网页、Node、Electron、Python、CLI 和 Harness 都通过 `http://127.0.0.1:17654` 调用同一个 Agent。

```text
Web / Node / Electron / Python / CLI / Harness
                  |
          loopback HTTP
                  |
         Windows Agent EXE
         - 全局状态快照
         - 请求去重
         - TDX/THS 独立 300 ms 最终值合并
         - 共享 10 min 活跃期：300 ms 轮询
         - 活跃期结束后 10 s 持续低频轮询
                  |
              TDX / THS
```

`native/core` 只静态链接进 Agent 和原生测试，不再提供 Node-API、C ABI 或 Python 原生运行时。

## 目标轮询生命周期

runtime 为 TDX 和 THS 各维护一个进程级轮询 session。首次发现目标时，session 缓存 PID、进程创建时间、模块基址、模块大小、进程句柄和已验证的代码偏移；目标进程身份不变且小范围代码读取持续成功时，后续轮询直接复用这些信息，不再重复枚举进程、枚举模块或扫描模块映像。

TDX 与 THS 分别维护读取期限，但共享一个 10 分钟活跃期限。任意一端代码发生变化、从不可读恢复为可读，或调度器消费非空待设置代码时，两端共同进入 `hot`，按 300 ms 周期读取；共享期限结束后共同进入 `warm`，按 10 s 周期持续低频读取，不会停止轮询。`active` 表示共享活跃期限仍然有效。健康检查和状态读取不续期，设置请求通过条件变量立即唤醒并优先于普通读取。

TDX 和 THS 分别缓存最小权限的读取句柄、PID、进程创建时间、模块信息和已验证地址。代码读取与签名读取失败都立即重试一次；再次失败后校验进程身份并重新打开读句柄，不能在清空地址后继续用可疑句柄扫描。一次完整解析无论是无法读取模块内存，还是能够读取但找不到有效动态地址或 fallback，都会关闭并重置该端完整读 session；下一次恢复重新搜索进程、枚举模块并打开句柄，即使最终仍发现同一 PID，也不会复用已失效的模块和句柄状态。该端保留 4–60 s 地址恢复退避，不影响另一端轮询或写队列。普通进程发现按 250 ms–2 s 退避，完整地址解析按有限工作预算分段执行，使设置任务可以抢占扫描。解析只扫描 PE 可执行节，并验证所有动态候选和 fallback。TDX 和普通 THS 代码必须是恰好六个连续 ASCII 数字；THS 读取额外识别其内部 `0dddddd` 形式并仅移除一个前导 `0`，其他七位数字串仍无效。

THS 写入使用与读取分离的最小权限写句柄；相同进程身份下优先复用，失效后重新获取并最多重试一次。每次命令单独执行 `VirtualAllocEx`，远程地址从不跨命令缓存或复用；即使消息返回成功，payload 也会通过复制的清理句柄保留一个短暂宽限期，避免 THS 异步消费尚未结束时释放。消息超时使用更长的有界延迟清理。

## 目录职责

| 目录 | 职责 |
| --- | --- |
| `native/core` | Agent 内部的目标发现、读取、写入与调度 |
| `native/agent` | 单实例 Agent、loopback HTTP 与自定义协议 |
| `packages/client` | HTTP 客户端、CLI、launcher 和内嵌裸 Agent |
| `python` | PyPI HTTP 客户端、CLI、launcher 和内嵌裸 Agent |
| `setup` | 用户级 NSIS 安装程序 |
| `skills/tdx-ths-linker` | Harness/Codex 操作边界 |

## 单一 Agent、三种封装

发布流程只构建一次 `onclaw-tdx-ths-agent.exe`。相同字节和校验值进入 npm、PyPI wheel 与 Web 注册安装包：

```text
canonical bare Agent
   |-- npm package: agent/win-x64/
   |-- PyPI wheel: tdx_ths_linker/agent/win-x64/
   `-- registered Web installer -> Web download release
```

npm 与 PyPI 不安装、不注册，直接运行包内 Agent。Web 安装包会停止当前 Agent，将同一二进制放到 `%LOCALAPPDATA%\OnclawTdxThs`，注册 `onclaw-tdx-ths://` 并启动固定路径服务。此后 npm/PyPI 优先复用该安装版本。

## 安全边界

- Agent 只监听 `127.0.0.1`。
- 每个已接受 HTTP 连接都有有限收发期限；半开、不完整或不读取响应的连接到期后会被关闭，不能长期占用唯一服务线程。
- Agent 把 loopback 可达性视为调用权限，不按 `Host` 或 `Origin` 区分网页、CLI、Node 或 Harness；任意获浏览器许可访问 loopback 的网页均可读写。
- 自定义协议只负责启动或复用 Agent；HTTP 层继续严格校验请求大小、协议字段和业务参数。
- 所有调用共享一个 target-global 调度器，不会创建互相竞争的原生 Runtime。
