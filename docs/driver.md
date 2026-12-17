# CLI 驱动与 Harness

## 安装

```powershell
npm install tdx-ths-linker
npx --no-install tdx-ths-linker --version
```

npm 不运行 lifecycle 安装脚本。首次 CLI 调用会复用健康服务、优先启动 Web 安装版，否则直接启动包内裸 Agent。

launcher 会依次检查健康状态、启动已有 Web 安装版或包内 Agent，并等待 `/v1/health` 就绪。CLI 本身不读取或写入目标进程，也不修改注册表。

## 命令

```powershell
npx --no-install tdx-ths-linker --json --accept-license doctor
npx --no-install tdx-ths-linker --json --accept-license state
npx --no-install tdx-ths-linker --json --accept-license set 600825 --target tdx --wait
npx --no-install tdx-ths-linker --json --accept-license set 600825 --target ths --wait
```

`--wait` 查询命令自身的结构化状态，直到 Agent 通过目标端读回确认 `confirmed`，
或收到 `failed`/`timed_out`/`superseded`。它不再用一次全局状态读取推断命令成功。
命令进入同一个全局调度器，不能把“已接受”误报为“目标已切换”。

`accepted` 表示请求打开了 300 ms 最终值合并窗口，并不表示已经调用桌面软件；窗口内
后续请求返回 `coalesced` 并替换待派发 generation。窗口到期时只执行一次最终代码，
被替换的请求进入 `superseded`。

## 退出码

| 退出码 | 含义 |
| --- | --- |
| `0` | 成功 |
| `2` | 参数、配置或许可确认错误 |
| `3` | 目标不可用 |
| `4` | Agent 拒绝命令 |
| `5` | 最终状态确认超时 |
| `6` | Agent 启动、连接或初始化失败 |
| `10` | 未预期错误 |

Harness 与 Codex Skill 只调用该 CLI，不加载任何平台原生模块。

## 联动轮询语义

Agent 初始化后持续拥有唯一的 TDX/THS runtime。任意目标在代码变化、恢复可读或消费
设置请求后都会重置双端共享的 10 分钟活跃期限，两端按约 300 ms 周期轮询；期限结束后共同降为约 10 s 的低频轮询，而不是
停止读取。调用 `state` 只读取当前快照，不会人为延长活跃期限；调用 `set` 会立即唤醒
调度器，写任务优先于普通读取。

目标读取优先复用进程句柄和已验证地址。代码或签名读取失败会立即重读；仍失败时才校验进程
身份并刷新句柄/地址。完整解析无法读取模块内存，或能读取但找不到有效地址时，都会关闭失败端读 session，并在有界退避后重新搜索进程、枚举模块和打开句柄；即使重新发现同一 PID，也不复用旧模块/句柄状态。另一端轮询和写任务继续运行。THS 写句柄与读句柄分离并优先复用，但每次命令的远程内存地址
只属于该次尝试且绝不复用；成功消息的 payload 也会短暂延迟释放，清理使用复制句柄而不占用持久写句柄。上述 session、generation 和恢复信息均为 Agent 内部状态，不出现在
CLI、Node 或 Python 的公共字段中。

THS 读取兼容内部七位形式 `0dddddd`，对外只返回后六位；该规则不适用于其他七位数字串、TDX 或设置请求，因此公共代码契约仍是六位 ASCII 数字。

## Python 驱动

PyPI 提供相同的 Agent HTTP 边界：

```powershell
py -m pip install tdx-ths-linker
tdx-ths-linker-python ensure-agent
tdx-ths-linker-python --json --accept-license state
```

wheel 内嵌 canonical bare Agent，但不包含安装程序、DLL 或 PYD。Python 首次使用时执行幂等 Agent launcher。
