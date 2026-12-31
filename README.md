# TDX / THS Linker

在 Windows x64 上读取通达信和同花顺当前显示的代码，或从网页、脚本和命令行切换到指定证券。项目不提供行情、证券推荐或交易功能。

0.2.4 及更早版本存在稳定性问题。0.2.5 简化了联动协议并引入自定义板块，0.2.6 增加了独立的板块认证。0.2.7 支持恢复连接、变更配置和清除认证。**0.2.8** 扩展了可转债、指数和板块联动，并支持通达信 ETF。请同步升级 Agent 和 SDK。

![通达信与同花顺联动预览](https://raw.githubusercontent.com/onclaw-dev/tdx-ths-linker/main/imgs/preview6.png)

## 来自开发者的话

在使用 DeepSeek Harness 这类 AI 应用时，经常会看到一段值得验证的选股或分析逻辑，很想马上预览它对应的 K 线特征。但把代码一个个复制出来、再逐个输入交易软件，过程实在繁琐。如果能够让 AI 或工具提交代码，自己只用鼠标点一点，就能在熟悉的交易软件里快速查看结果，整个验证过程会自然很多。

从主观观察 K 线的效率来说，通达信与同花顺这类主流交易软件仍然有成熟、顺手的预览体验。因此，我先用 C++ 实现了通达信与同花顺之间的代码读取、设置和联动。完成桌面端联动后，又希望这套能力能够被不同技术栈直接复用：如果网页只需引入一个模块，就能获得相同的联动能力，那么 AI 应用、研究工具和临时页面都可以更快地把逻辑变成可观察的结果。

于是有了 TDX / THS Linker 的全场景适配。项目通过一套共享 C++ runtime 和单实例 Agent，为 Web、Node / Electron、Python、CLI、Harness，以及能够访问本机 HTTP 服务的 Windows 原生程序，提供统一的通达信、同花顺股票代码读取与设置能力。不同调用端不再分别持有桌面软件资源，而是共同复用一个本地联动服务。

TDX / THS Linker 是开源、免费的本地工具，不提供行情数据、证券推荐或交易能力。服务仅监听 `127.0.0.1`；npm 与 PyPI 不安装软件、不写注册表；只有用户主动运行 Web 安装包时，才会安装固定路径 Agent 并注册浏览器唤醒协议。

在 Windows x64 上读取或切换通达信、同花顺当前显示的证券，管理两端的自定义板块。

[界面预览](https://raw.githubusercontent.com/onclaw-dev/tdx-ths-linker/main/imgs/preview6.png) · [联动](#联动) · [板块](#板块) · [Python](#python) · [npm](#npm) · [Web](#web) · [Skill](#skill) · [License](#license)

# 功能

| 接口 | 描述 | 参数 | 返回结果 |
|---|---|---|---|
| `GET /v1/health` | 检查 Agent 是否在线 | 无 | `ok`、协议版本、Agent 版本、可写目标 |
| `POST /v1/initialize` | 启动桌面联动 | `licenseAccepted` | `ok`、`licenseState`、`runtimeHealth`、`message` |
| `GET /v1/state` | 读取两端当前证券 | 无 | `tdx`、`ths`、`stale`、运行状态 |
| `POST /v1/set-code` | 切换指定客户端的证券 | `target`、`code`、`clientId`、`requestId` | `accepted`、`status`、请求标识 |
| `POST /v1/sector` · `initialize` | 配置或恢复板块访问 | `target`、`mode`，按模式提供凭据、目录、权限或绑定 | 与 `authState` 相同 |
| `POST /v1/sector` · `authState` | 检测板块访问能力 | `target` | `configured`、`authenticated`、`status`、范围和绑定摘要 |
| `POST /v1/sector` · `list` | 列出可访问的板块 | `target` | `sectors`，每项含 `id`、`name` |
| `POST /v1/sector` · `get` | 读取板块成员 | `target`、`id` 或 `name` | `id`、`name`、`codes` |
| `POST /v1/sector` · `create` | 新建空板块 | `target`、`name` | `id`、`created`、`verified` |
| `POST /v1/sector` · `update` | 增删、替换或清空成员 | `target`、`id` 或 `name`、`mode`，按需传 `codes`、`createIfMissing` | `verified`、变更数量、`failed` |
| `POST /v1/sector` · `rename` | 重命名通达信板块 | `target: "tdx"`、`id` 或 `name`、`newName` | `id`、新名称、`verified` |
| `POST /v1/sector` · `delete` | 删除整个板块 | `target`、`id` 或 `name` | `id`、`name`、`verified` |

所有接口共用本机 Agent。POST 请求使用 `Content-Type: application/json`。`target` 取 `tdx`（通达信）或 `ths`（同花顺）。下方示例中，空行上方为请求，下方为响应。

**检查服务**

```http
GET http://127.0.0.1:17654/v1/health

{"ok":true,"protocolVersion":1,"agentVersion":"0.2.8","writableTargets":["tdx","ths"],"writeAuthorized":true}
```

## 联动

打开目标软件，初始化后查询状态。`/v1/set-code` 的 `code` 是六位字符串。

| 品种 | 代码开头或完整代码 | 通达信前缀 | 同花顺首字节 |
|---|---|---|---|
| 沪市股票（含科创板） | 6 | 支持 | 支持 |
| 深市股票（含创业板） | 00、30 | 支持 | 支持 |
| 北证股票 | 920 | 支持 | 支持 |
| 沪市可转债 | 110、111、113、118 | 支持 | 支持 |
| 深市可转债 | 123、127、128 | 支持 | 支持 |
| 沪市 ETF | 50、51、52、56、58 | 支持 | 暂不支持 |
| 深市 ETF | 15、16、18 | 支持 | 暂不支持 |
| 沪市指数 | `1A0001`、`1B0688` | 转换为 `000001`、`000688` | 支持 |
| 深市指数 | 399 | 支持 | 支持 |
| 北证指数 | 899 | 支持 | 支持 |
| 通达信板块 | 880、881、888 | 支持 | — |
| 同花顺行业及概念板块 | 881、885 | — | 支持 |

```sh
tdx-ths-linker --json set 881359 --target tdx
tdx-ths-linker --json set 885942 --target ths
tdx-ths-linker --json set 510300 --target tdx
tdx-ths-linker --json set 1B0688 --target both
```

直接传入 `000001`、`000688` 时按深市股票处理。通达信也可使用 `999999` 设置上证指数。通达信回读只包含数字，`000001`、`000688` 无法单凭代码区分沪市指数和深市股票，反向跟随时不会自动还原指数别名。

**初始化联动**

```http
POST http://127.0.0.1:17654/v1/initialize
{"licenseAccepted":true}

{"ok":true,"licenseState":"accepted","message":"onclaw-tdx-ths runtime initialized","runtimeHealth":"initializing"}
```

**获取状态**（响应节选）

```http
GET http://127.0.0.1:17654/v1/state

{
  "initialized":true, "runtimeHealth":"ready", "stale":false,
  "tdx":{"available":true,"code":"600519","health":"ready","lastError":""},
  "ths":{"available":true,"code":"000001","health":"ready","lastError":""}
}
```

读取前检查 `stale: false` 和目标的 `available: true`。持续联动可用 [Electron 示例](https://github.com/onclaw-dev/tdx-ths-linker/tree/main/examples/electron)选择跟随方向。

**切换证券**

```http
POST http://127.0.0.1:17654/v1/set-code
{"target":"tdx","code":"000001","clientId":"web-demo","requestId":"req-1"}

{"ok":true,"accepted":true,"status":"accepted","target":"tdx","code":"000001","clientId":"web-demo","requestId":"req-1","message":"command queued"}
```

`clientId` 标识调用方，`requestId` 每次新请求换一个。两者限 1–128 位字母、数字或 `-_.:`。`accepted: true` 表示 Agent 已接受请求。同一目标在 300 毫秒内只派发最后一次请求，可再次查询 `state` 确认显示结果。

## 板块

**首次配置用 `replace`，以后启动先调用 `authState`。** 同花顺和通达信独立配置，可以只接入一端。只使用板块功能时，无需启动桌面联动。

板块请求统一发往 `POST http://127.0.0.1:17654/v1/sector`。以下 JSON 示例为请求体，`http` 示例在空行后附有响应。

### 认证与连接

| 我要做什么 | `action` | `mode` |
|---|---|---|
| [首次登录或设置目录](#首次配置)、[更换账号或目录](#变更认证和权限) | `initialize` | `replace` |
| [重启后检查能否继续使用](#再次启动) | `authState` | 省略 |
| 主动重新连接，保留原配置 | `initialize` | `restore` |
| [改前缀、改写权限或取消保存密码](#变更认证和权限) | `initialize` | `update` |
| [清除一端的本地认证和配置](#清除认证) | `initialize` | `clear` |

#### 首次配置

Agent 使用 Windows DPAPI 将会话和配置按当前用户加密保存到 `%LOCALAPPDATA%\OnclawTdxThsData\{tdx,ths}\session.bin`。应用无需另存凭据或路径。板块和成员仍从各自的数据源读取。

**同花顺**可选以下任一方式。即使不保存密码，重启后也能继续使用有效的 Cookie。

| 登录方式 | 本机保存 | Cookie 失效后 |
|---|---|---|
| 账号密码，默认 `rememberPassword: false` | Cookie | 重新登录 |
| 账号密码，`rememberPassword: true` | Cookie 和账号密码 | 读取时尝试自动续登 |
| 直接提交含 `userid` 的 Cookie | 新 Cookie，清除旧账号密码 | 提交新 Cookie 或重新登录 |

```json
{
  "target": "ths",
  "action": "initialize",
  "mode": "replace",
  "username": "<账号>",
  "password": "<密码>",
  "rememberPassword": false
}
```

```json
{"target":"ths","action":"initialize","mode":"replace","cookie":"userid=<用户ID>; <其他会话字段>"}
```

**通达信**需要指定包含 `T0002\blocknew` 的安装根目录。指定目录后，即使没有开启桌面联动，也能读取本地板块。

```http
POST http://127.0.0.1:17654/v1/sector
{"target":"tdx","action":"initialize","mode":"replace","path":"D:\\new_tdx"}

{
  "target":"tdx","configured":true,"authenticated":true,"status":"ready",
  "explicitDirectory":true,"prefix":"LK","writable":false,"bindingId":"<当前绑定>"
}
```

显式 `replace` 必须传 `path`。传 `""` 会改为跟随当前桌面联动目录，未连接时返回 `unavailable`。指定的非空目录验证失败会返回错误，保留原配置。

两端默认只读，只能访问名称以 `LK` 开头的板块。首次配置时可传 `prefix` 指定非空前缀，传 `writable: true` 开启写入。按 ID 访问时也受前缀限制。

#### 再次启动

应用、Agent 或 Windows 重启后，依次查询需要的目标。每一端只要 `authenticated` 为 `true`，就可以调用 `list` 和 `get`。无需重新提交凭据或目录。

```http
{"target":"ths","action":"authState"}

{
  "target":"ths","configured":true,"authenticated":true,"status":"ready",
  "authMethod":"password","passwordSaved":false,
  "prefix":"LK","writable":false,"bindingId":"<当前绑定>"
}
```

```python
from tdx_ths_linker import Client

with Client() as client:
    for target in ("tdx", "ths"):
        state = client.get_sector_auth_state(target)
        if state["authenticated"]:
            print(target, client.list_sectors(target)["sectors"])
        else:
            print(target, state.get("status", "unknown"))
```

用户点击「重新连接」时也可用 `restore`，检测结果与 `authState` 相同。

```json
{"target":"tdx","action":"initialize","mode":"restore"}
```

**不要用省略 `mode` 的 `initialize` 恢复连接。** 为兼容旧调用，省略 `mode` 会按替换处理，通达信省略 `path` 还会清除原指定目录。旧 Agent 缺少字段时，按未知状态处理并升级配套组件。

#### 变更认证和权限

先从该端 `authState` 结果中取得 `bindingId`，将它填入下例的 `expectedBindingId`。`update` 和 `clear` 必须提供当前绑定，更换认证时也建议提供。

**换账号、Cookie 或安装目录**时，按首次配置的格式提交新值。验证失败保留原配置。`replace` 会将省略的前缀、写权限和保存密码选项恢复为默认值，需要保留的设置请一并传入。

```json
{
  "target": "ths", "action": "initialize", "mode": "replace",
  "expectedBindingId": "<当前绑定>",
  "username": "<新账号>", "password": "<新密码>",
  "rememberPassword": true, "prefix": "LK", "writable": false
}
```

**只改前缀或写权限**时，用 `update` 只传需要修改的字段。下面的请求保留通达信原安装目录。

```json
{"target":"tdx","action":"initialize","mode":"update","expectedBindingId":"<当前绑定>","prefix":"AI","writable":true}
```

**取消保存密码**会删除保存的账号密码，保留当前 Cookie。重新开启自动续登需要用 `replace` 提交账号密码并设置 `rememberPassword: true`。

```json
{"target":"ths","action":"initialize","mode":"update","expectedBindingId":"<当前绑定>","rememberPassword":false}
```

#### 清除认证

`initialize` 的 `clear` 只清除指定端的本地会话和配置，保留实际板块及成员。通达信清除后也会停止跟随桌面联动目录。

```json
{"target":"ths","action":"initialize","mode":"clear","expectedBindingId":"<当前绑定>"}
```

#### 认证状态

`initialize` 和 `authState` 返回相同结构。`configured` 表示已有配置，`authenticated` 表示当前可以访问。已保存配置的目标也可能暂时不可用。

| `status` | 含义 | 建议处理 |
|---|---|---|
| `unconfigured` | 尚未配置 | 首次登录或设置目录 |
| `ready` | 可以访问 | 读取板块，按 `writable` 判断能否写入 |
| `login_required` | 会话失效 | 重新登录或提交新 Cookie |
| `interaction_required` | 需要人工处理 | 请用户检查账号并重新认证 |
| `unavailable` | 目录、网络或续登暂不可用 | 保留已展示的数据，暂停写入，稍后重试 |

同花顺的 `authMethod` 表示登录方式，旧记录无法确定时省略。`passwordSaved` 表示是否保存了续登凭据。通达信的 `explicitDirectory` 表示是否指定了安装目录。接口不返回登录名、密码、Cookie 或完整路径。

#### 接入注意事项

- **共享配置**　Agent 不按 Host 或 Origin 授权。任何能访问它的网页或程序都能修改配置和权限。请只在可信页面输入凭据，按需开启写入。
- **防止写错目标**　同步时保留 `list` 或 `get` 返回的 `bindingId`，写入时作为 `expectedBindingId` 传回。同花顺必填，通达信兼容未传绑定的旧调用。账号、目录、前缀或写权限变化后，重新核对关联并生成同步计划。
- **SDK 和 CLI**　Node/Web 使用 `getSectorAuthState` 和 `initializeSector`，Python 使用 `get_sector_auth_state` 和 `initialize_sector`，参数名对应 `expected_binding_id` 和 `remember_password`。SDK 按目标缓存 `initialize`、`list` 和 `get` 返回的绑定，查询状态不会更改缓存。两种 CLI 的 `sector initialize --target ths` 都从标准输入读取 JSON，省略 `action` 和 `target`。
- **重试**　同花顺自动续登尝试至少间隔 15 分钟。续登遇到网络错误后，可在等待期结束后再次读取。收到 `sector_busy` 时等待当前请求完成，再有限重试，写入结果不明时先回读。

### 板块操作

以下写入示例假设对应端已开启 `writable`。按名称或 ID 定位时二选一，重名时使用 ID。**`action: "update"` 修改板块成员，其中 `mode: "clear"` 会清空该板块的全部成员。** 清除本地认证请使用 [`action: "initialize"`](#清除认证)。

**列出板块**

```http
{"target":"ths","action":"list"}

{"target":"ths","sectors":[{"id":"0_12","name":"LK观察"}],"bindingId":"<当前绑定>"}
```

**读取成员**

```http
{"target":"ths","action":"get","id":"0_12"}

{"target":"ths","id":"0_12","name":"LK观察","codes":["000001"],"created":false,"verified":true,"bindingId":"<当前绑定>"}
```

**新建板块**

```http
{"target":"tdx","action":"create","name":"LK观察"}

{"target":"tdx","id":"LK1000","name":"LK观察","created":true,"verified":true,"verificationScope":"disk","warning":"tdx_catalog_reload_unverified"}
```

**更新成员**

```http
{"target":"ths","action":"update","id":"0_12","mode":"add","codes":["600519"],"expectedBindingId":"<当前绑定>"}

{
  "target":"ths","id":"0_12","name":"LK观察","mode":"add","created":false,
  "verified":true,"requested":1,"added":1,"removed":0,"unchanged":1,"total":2,"failed":[]
}
```

- `mode` 为 `add`（追加）、`remove`（移除）或 `replace`（覆盖）时，传入 1–1000 个六位数字字符串，自动去重。`clear` 清空全部成员，须省略 `codes`。
- 按名称 `add` 或 `replace` 时可传 `createIfMissing: true`。支持沪深京 A 股、沪深可转债和 `588`、`589` 开头的沪市 ETF。
- 批量写入可能部分完成。`verified: false` 时检查 `failed`，超时后先回读再决定是否重试。

通达信返回 `verificationScope: "disk"` 表示已核对磁盘文件。新建、改名或删除后，桌面可能需要重启才会刷新。文件只保存沪、深、京市场和代码，回迁时需另行核对同花顺细分市场标识。

**重命名板块**（仅通达信）

```http
{"target":"tdx","action":"rename","id":"LK1000","newName":"LK跟踪"}

{"target":"tdx","id":"LK1000","name":"LK跟踪","created":false,"verified":true,"verificationScope":"disk","warning":"tdx_catalog_reload_unverified"}
```

**删除板块**

```http
{"target":"tdx","action":"delete","id":"LK1000"}

{"target":"tdx","id":"LK1000","name":"LK跟踪","created":false,"verified":true,"verificationScope":"disk","warning":"tdx_catalog_reload_unverified"}
```

板块请求被拒绝时返回 HTTP 400，例如 `{"error":"sector_read_only"}`。

# 安装

按使用场景选择一种方式。npm 和 Python 包内嵌裸 Agent，不运行安装程序或写入注册表。浏览器需要用 Web 安装包注册唤醒协议。

## Python

支持 Python 3.9 及以上版本。

```powershell
py -m pip install tdx-ths-linker
```

### 使用示例

```python
from tdx_ths_linker import Client

with Client(license_accepted=True) as client:
    state = client.get_state()
    print(state.tdx.code, state.ths.code)
    print(client.set_code("tdx", "600519").accepted)
```

[联动示例](https://github.com/onclaw-dev/tdx-ths-linker/blob/main/examples/python/basic.py) · [板块示例](https://github.com/onclaw-dev/tdx-ths-linker/blob/main/examples/python/sector_auth.py)

```powershell
tdx-ths-linker-python --json state
tdx-ths-linker-python --json set 600519 --target tdx
```

<details>
<summary>直接发送 HTTP 请求</summary>

[Python HTTP 示例](https://github.com/onclaw-dev/tdx-ths-linker/blob/main/examples/python/http_client.py)使用 Web 安装包注册的唤醒协议。安装后在项目根目录执行以下命令。

```powershell
py -m pip install requests
py .\examples\python\http_client.py
Invoke-RestMethod http://127.0.0.1:17654/v1/state
```

</details>

## npm

```powershell
npm install tdx-ths-linker
```

### 使用示例

在 [Node.js ES 模块](https://github.com/onclaw-dev/tdx-ths-linker/blob/main/examples/node/basic.mjs)中调用。

```js
import { createAgentClient } from "tdx-ths-linker";
import { ensureAgent } from "tdx-ths-linker/runtime";

await ensureAgent();
const client = createAgentClient();
const init = await client.initialize(true);
if (!init.ok) throw new Error(init.message);
console.log(await client.getState());
console.log(await client.setCode("ths", "600519"));
```

```powershell
npx --no-install tdx-ths-linker --json state
npx --no-install tdx-ths-linker --json set 600519 --target ths
```

<details>
<summary>从项目根目录运行 Electron 示例</summary>

```powershell
npm --prefix .\examples\electron install
npm --prefix .\examples\electron start
```

</details>

## Web

下载 [Windows 安装包](https://github.com/onclaw-dev/tdx-ths-linker/releases/latest/download/onclaw-tdx-ths-setup-win-x64.exe)并运行，也可以使用 PowerShell 安装。

```powershell
Invoke-WebRequest "https://github.com/onclaw-dev/tdx-ths-linker/releases/latest/download/onclaw-tdx-ths-setup-win-x64.exe" -OutFile .\linker-setup.exe
Start-Process .\linker-setup.exe -Wait
```

### HTML 示例

将下方代码保存为网页，双击 HTML 文件后点击按钮唤醒 Agent。如浏览器询问本地网络访问权限，请允许访问。也可直接使用[完整网页示例](https://github.com/onclaw-dev/tdx-ths-linker/blob/main/examples/web-quickstart/index.html)。

```html
<!doctype html>
<meta charset="utf-8">
<button id="connect">连接并读取状态</button>
<pre id="output"></pre>
<script type="module">
  import { createWebLinker } from "https://cdn.jsdelivr.net/npm/tdx-ths-linker@0.2.8/dist/index.mjs";

  const web = createWebLinker();
  const output = document.querySelector("#output");
  document.querySelector("#connect").onclick = async () => {
    try {
      const result = await web.connect({ licenseAccepted: true });
      if (!result.ok) throw new Error(result.message);
      output.textContent = JSON.stringify(await web.client.getState(), null, 2);
    } catch (error) {
      output.textContent = error.message;
    }
  };
</script>
```

## Skill

先按 [npm](#npm) 安装客户端，再将 [tdx-ths-linker Skill](https://github.com/onclaw-dev/tdx-ths-linker/tree/main/skills/tdx-ths-linker) 复制到项目的 `.agents\skills`。在本仓库根目录可直接执行以下命令。

```powershell
New-Item -ItemType Directory -Force .\.agents\skills | Out-Null
Copy-Item .\skills\tdx-ths-linker .\.agents\skills\ -Recurse -Force
```

### 使用示例

在 DeepSeek Harness 中输入[提示词](https://github.com/onclaw-dev/tdx-ths-linker/blob/main/examples/deepseek-harness/example-prompts.md)。

```text
请使用 tdx-ths-linker 读取通达信和同花顺当前显示的证券代码。
请列出通达信中以 LK 开头的板块，并读取 LK观察 的成员。
```

# License

[Apache License 2.0](LICENSE)
