# TDX / THS Linker

在 Windows x64 上读取通达信和同花顺当前显示的代码，或从网页、脚本和命令行切换到指定证券。项目不提供行情、证券推荐或交易功能。

版本<=0.2.4存在设计bug,稳定性不足

版本0.2.5重构设计，简化协议，引入tdx、ths自定义板块的能力。

![通达信与同花顺联动预览](https://raw.githubusercontent.com/onclaw-dev/tdx-ths-linker/main/imgs/preview6.png)

## 来自开发者的话

在使用 DeepSeek Harness 这类 AI 应用时，经常会看到一段值得验证的选股或分析逻辑，很想马上预览它对应的 K 线特征。但把代码一个个复制出来、再逐个输入交易软件，过程实在繁琐。如果能够让 AI 或工具提交代码，自己只用鼠标点一点，就能在熟悉的交易软件里快速查看结果，整个验证过程会自然很多。

从主观观察 K 线的效率来说，通达信与同花顺这类主流交易软件仍然有成熟、顺手的预览体验。因此，我先用 C++ 实现了通达信与同花顺之间的代码读取、设置和联动。完成桌面端联动后，又希望这套能力能够被不同技术栈直接复用：如果网页只需引入一个模块，就能获得相同的联动能力，那么 AI 应用、研究工具和临时页面都可以更快地把逻辑变成可观察的结果。

于是有了 TDX / THS Linker 的全场景适配。项目通过一套共享 C++ runtime 和单实例 Agent，为 Web、Node / Electron、Python、CLI、Harness，以及能够访问本机 HTTP 服务的 Windows 原生程序，提供统一的通达信、同花顺股票代码读取与设置能力。不同调用端不再分别持有桌面软件资源，而是共同复用一个本地联动服务。

TDX / THS Linker 是开源、免费的本地工具，不提供行情数据、证券推荐或交易能力。服务仅监听 `127.0.0.1`；npm 与 PyPI 不安装软件、不写注册表；只有用户主动运行 Web 安装包时，才会安装固定路径 Agent 并注册浏览器唤醒协议。

## 快速开始

先打开通达信（`tdx`）或同花顺（`ths`），再选一种接入方式。下方命令使用 PowerShell，涉及仓库文件的命令从项目根目录执行。读取状态不会切换代码，**设置示例会改变目标软件当前显示的证券**。

[Web](#web) · [Node.js](#nodejs) · [npm CLI](#npm-cli) · [Python](#python) · [Python CLI](#python-cli) · [HTTP](#http) · [Electron](#electron) · [DeepSeek Harness](#deepseek-harness)

### Web

[网页示例](https://github.com/onclaw-dev/tdx-ths-linker/blob/main/examples/web-quickstart/index.html) · [Windows 安装包](https://github.com/onclaw-dev/tdx-ths-linker/releases/latest/download/onclaw-tdx-ths-setup-win-x64.exe)

**安装**　从 GitHub Releases 下载并运行安装包，按界面提示完成安装。

```powershell
Invoke-WebRequest "https://github.com/onclaw-dev/tdx-ths-linker/releases/latest/download/onclaw-tdx-ths-setup-win-x64.exe" -OutFile .\linker-setup.exe
Start-Process .\linker-setup.exe -Wait
```

**调用**　双击 HTML 或运行以下命令打开示例。点击「已安装，唤醒并连接」，输入六位代码，选择「提交 TDX」或「提交 THS」。

```powershell
Start-Process .\examples\web-quickstart\index.html
```

在自己的网页中，使用 npm 安装 `tdx-ths-linker` 并在按钮点击事件中发起连接。

```js
import { createWebLinker } from "tdx-ths-linker";

const web = createWebLinker();
document.querySelector("#connect").addEventListener("click", async () => {
  const result = await web.connect({ licenseAccepted: true });
  if (!result.ok) return console.error(result.message);
  console.log(await web.client.getState());
});
```

### Node.js

**安装**

```powershell
npm install tdx-ths-linker
```

**调用**　执行 [basic.mjs](https://github.com/onclaw-dev/tdx-ths-linker/blob/main/examples/node/basic.mjs) 读取状态。

```powershell
node .\examples\node\basic.mjs
```

在自己的 ES 模块中读取两端代码并向通达信提交切换请求。

```js
import { createAgentClient } from "tdx-ths-linker";
import { ensureAgent } from "tdx-ths-linker/runtime";

await ensureAgent();
const client = createAgentClient({ clientId: "node-example" });
const init = await client.initialize(true);
if (!init.ok) throw new Error(init.message);
const state = await client.getState();
console.log(state.tdx.code, state.ths.code);
console.log(await client.setCode("tdx", "600825"));
```

### npm CLI

**安装**

```powershell
npm install tdx-ths-linker
```

**调用**　依次检查环境、读取状态和设置同花顺。将目标改为 `both` 可同时提交给两端。

```powershell
npx --no-install tdx-ths-linker --json doctor
npx --no-install tdx-ths-linker --json state
npx --no-install tdx-ths-linker --json set 600825 --target ths
```

### Python

**安装**　使用 Python 3.9 或更高版本。

```powershell
py -m pip install tdx-ths-linker
```

**调用**　[basic.py](https://github.com/onclaw-dev/tdx-ths-linker/blob/main/examples/python/basic.py) 默认只读取。指定代码和目标时才会提交设置请求。

```powershell
py .\examples\python\basic.py
py .\examples\python\basic.py --target tdx --code 600825
```

在自己的 Python 程序中调用客户端。

```python
from tdx_ths_linker import Client

with Client(license_accepted=True) as client:
    state = client.get_state()
    print(state.tdx.code, state.ths.code)
    print(client.set_code("ths", "600825").accepted)
```

### Python CLI

**安装**

```powershell
py -m pip install tdx-ths-linker
```

**调用**　依次检查环境、读取状态和设置通达信。

```powershell
tdx-ths-linker-python --json doctor
tdx-ths-linker-python --json state
tdx-ths-linker-python --json set 600825 --target tdx
```

### HTTP

**安装**　[http_client.py](https://github.com/onclaw-dev/tdx-ths-linker/blob/main/examples/python/http_client.py) 通过 Web 版注册的协议唤醒 Agent。先完成 [Web 安装](#web)，再安装 Python HTTP 库。

```powershell
py -m pip install requests
```

**调用**　运行脚本初始化 Agent 并读取状态。其他语言也可以直接请求同一个本机服务。

```powershell
py .\examples\python\http_client.py
$base = "http://127.0.0.1:17654/v1"
Invoke-RestMethod "$base/state"
$body = @{
  target = "ths"
  code = "600825"
  clientId = "powershell-example"
  requestId = [guid]::NewGuid().ToString()
} | ConvertTo-Json
Invoke-RestMethod "$base/set-code" -Method Post -ContentType "application/json" -Body $body
```

### Electron

**安装**　[完整示例](https://github.com/onclaw-dev/tdx-ths-linker/tree/main/examples/electron) 已包含 Electron 和客户端依赖。

```powershell
npm --prefix .\examples\electron install
```

**调用**　启动后在示例窗口中完成初始化，点击「读取状态」或「设置 TDX」。选择联动方向后，点击「启动联动」即可跟随源端的代码变化。

```powershell
npm --prefix .\examples\electron start
```

### DeepSeek Harness

**安装**　将 [Skill](https://github.com/onclaw-dev/tdx-ths-linker/tree/main/skills/tdx-ths-linker) 复制到项目的 `.agents\skills` 目录。

```powershell
npm install tdx-ths-linker
New-Item -ItemType Directory -Force .\.agents\skills | Out-Null
Copy-Item .\skills\tdx-ths-linker .\.agents\skills\ -Recurse -Force
```

**调用**　在 Harness 中输入以下[示例提示词](https://github.com/onclaw-dev/tdx-ths-linker/blob/main/examples/deepseek-harness/example-prompts.md)。

```text
请使用 tdx-ths-linker 读取通达信和同花顺当前显示的代码。
请向同花顺提交代码 600825，并报告请求是否已被接受。
```

## AI 批量编辑自定义板块（实验性）

需要运行包含 `POST /v1/sector` 的新版 Agent。现有安装包或内嵌 EXE 如果返回 `not_found`，请先退出旧 Agent，再启动本次源码构建的版本。板块操作独立于桌面选股，只管理普通自定义组，不切换界面。

**默认关闭。** 下面的配置允许任何能访问本机 Agent 的网页或程序读取名称以 `AI` 开头的分组。单独打开写开关后，这些调用者也可以清空、删除这些组。请使用专用前缀，避免匹配私人分组。配置只在启动 Agent 的进程环境中生效。

```powershell
cmake -S . -B build/sector -DONCLAW_BUILD_TESTS=ON
cmake --build build/sector --config Release
$env:ONCLAW_SECTOR_PREFIX = "AI"
$env:ONCLAW_TDX_SECTOR_ENABLED = "true"
# 通达信默认从当前会话的 TdxW.exe 发现目录，也可指定可信的绝对路径
# $env:ONCLAW_TDX_HOME = "D:\new_tdx"
# 同花顺按需启用，文件为当前用户可读的单行 Cookie 值
# $env:ONCLAW_THS_SECTOR_ENABLED = "true"
# $env:ONCLAW_THS_COOKIE_FILE = "D:\Private\ths.cookie"
# 确认允许修改专用分组后再取消下一行注释
# $env:ONCLAW_SECTOR_WRITE_ENABLED = "true"
Start-Process .\build\sector\Release\onclaw-tdx-ths-agent.exe
```

- 通达信板块只通过本地 `T0002\blocknew` 目录读写，无需安装插件。显式指定 `ONCLAW_TDX_HOME` 后也可以在通达信关闭时编辑。目录缺失或无法安全访问时操作失败。
- **旧配置迁移**　无需设置 `ONCLAW_TDX_SECTOR_DRIVER`。旧值 `auto` 和 `file` 均使用文件驱动。此前设置为 `tq` 的用户请移除该变量并重启 Agent，否则板块请求会返回 `tdx_invalid_driver`。
- **运行中优先编辑已建板块。** 在通达信里预建“AI观察”，再用 `update` 批量编辑。V7.70 实测重新打开板块设置可以读取外部修改的成员。外部新建的组在重启通达信后才显示，取消勾选“缓存板块”后重新打开设置也未显示外部改名。文件结果的 `verificationScope: "disk"` 表示只核对磁盘。创建（含自动创建）、改名和删除会提示 `tdx_catalog_reload_unverified`。不要据此声称界面已更新，也不要在旧设置窗口中保存覆盖新索引。
- 文件驱动按每条 120 字节读取 `blocknew.cfg`，新名称按 GBK 编码最多 47 字节。创建时分配未占用的 `AI1000` 至 `AI9999` 简称。成员文件支持深、沪、京前缀 0、1、2，保留已有成员相对顺序，新成员按代码排序追加。保留系统组 ZXG、TJG。无法识别的格式、链接或检测到的并发修改会阻止写入。
- 每次替换文件保留上一版 `.onclaw.bak`，删除板块时也保留成员文件备份。索引和成员可能分步更新，备份会轮换。避免并发编辑。如需恢复，请先关闭通达信和 Agent，另存当前目录，再核对备份中的简称与成员是否对应。
- 同花顺使用用户自行登录后的 Web 会话。可用 `ONCLAW_THS_COOKIE` 代替文件，优先读取该变量。不要把 Cookie 放进请求、命令参数、仓库或 AI 对话。过期后手动更新。云端写入与桌面刷新可能有延迟。
- 以下 CLI 示例使用本次构建的客户端（先执行 `npm run build:client`）。第一条只读，第二条会创建或覆盖指定板块。Python CLI 使用相同参数。

```powershell
node packages/client/dist/cli-bin.mjs --json sector list --target tdx
node packages/client/dist/cli-bin.mjs --json sector update --target tdx --name AI观察 --mode replace --codes 600000,000001 --create-if-missing
```

Node 和 Web 使用同一个 client。以下调用会追加成员。

```js
const result = await client.updateSector({
  target: "tdx", name: "AI观察", mode: "add",
  codes: ["600000", "000001"], createIfMissing: true
});
console.log(result.verified, result.failed);
```

```python
result = client.update_sector("tdx", name="AI观察", mode="add",
                              codes=["600000", "000001"], create_if_missing=True)
print(result["verified"], result["failed"])
```

| HTTP action / CLI 子命令 | Node、Web | Python | 参数 |
|---|---|---|---|
| list | listSectors | list_sectors | target |
| get | getSector | get_sector | name 或 id，返回 codes |
| create | createSector | create_sector | name |
| rename | renameSector | rename_sector | name 或 id，加 newName，仅 TDX |
| delete | deleteSector | delete_sector | name 或 id |
| update | updateSector | update_sector | name 或 id，加 mode |

HTTP 使用 JSON，例如 `{"action":"get","target":"tdx","name":"AI观察"}`。每次指定一个 target，取值为 tdx 或 ths。CLI 使用 `--name` 或 `--id`，重命名用 `--new-name`。同名冲突需指定 ID。

`add` 追加，`remove` 移除，`replace` 覆盖成员集合。提交 1 至 1000 个六位 ASCII 数字字符串，按代码去重，不保证顺序。仅 `clear` 可显式清空，此时省略 codes。只有按名称追加或覆盖可指定 `createIfMissing`。市场根据代码前缀推断，仅用于支持的境内证券，无法识别的成员可能阻止整组编辑。

批量写入没有事务保证。TDX 一次替换成员文件。同花顺使用带版本的逐项请求，先新增再移除，90 秒后停止发起新修改。两端均回读确认。检查 `verified`、`added`、`removed`、`unchanged`、`total` 和差异代码 `failed`。部分完成时 CLI 返回 4，结果在 `error.details`。超时或无法验证时先重新读取，避免盲目重试。同时只处理一个板块请求，其余返回 `sector_busy`。

## 使用范围

- **设置**仅面向 A 股和可转债，传入六位数字。暂不支持按板块代码切换。
- **读取**只关注六位代码。同花顺内部七位表示的首位是市场前缀，当前版本已兼容 `0` 前缀，例如 `0881283` 返回 `881283`。
- **提交结果**中，`accepted: true` 表示 Agent 已接受请求。每端在 300 ms 内只派发最后一次提交的代码。需要查看实际显示的代码时，单独运行 `state`。

所有入口共用本机 Agent（`http://127.0.0.1:17654`）。任何能访问该端口的页面或程序均可请求切换代码，Agent 不按 Host 或 Origin 授权。npm 和 Python 包内嵌裸 Agent，不运行安装程序或写入注册表。只有 Web 安装包注册 `onclaw-tdx-ths://` 唤醒协议。

许可证为 GPL-3.0-only。
