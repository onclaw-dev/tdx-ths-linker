# TDX / THS Linker

在 Windows x64 上读取通达信和同花顺当前显示的代码，或从网页、脚本和命令行切换到指定证券。项目不提供行情、证券推荐或交易功能。

版本<=0.2.4存在设计bug,稳定性不足

版本0.2.5重构设计，简化协议，引入tdx、ths自定义板块的能力。

版本0.2.6优化板块的认证逻辑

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
| `POST /v1/sector` · `initialize` | 配置板块访问 | `target`、[同花顺凭据](#同花顺)或[通达信目录](#通达信)，可选 `prefix`、`writable` | `authenticated`，同花顺另有 `bindingId` |
| `POST /v1/sector` · `authState` | 查询板块认证状态 | `target` | `target`、`authenticated` |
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

{"ok":true,"protocolVersion":1,"agentVersion":"0.2.6","writableTargets":["tdx","ths"],"writeAuthorized":true}
```

## 联动

打开目标软件，初始化后查询状态。证券代码用六位数字字符串传递，保留前导零。同花顺内部代码 `0881283` 读作 `881283`。切换支持 A 股和可转债。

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

只使用板块功能时，无需初始化桌面联动。**已发布的 0.2.6 不含板块认证接口**，请使用包含以下接口的配套 Agent 和 SDK。

所有板块请求都发往 `POST http://127.0.0.1:17654/v1/sector`，用 JSON 字段 `action` 选择操作。两端独立保存配置，每次初始化都可传入以下参数。

| 参数 | 类型 | 默认值 | 作用 |
|---|---|---|---|
| `prefix` | string | `"LK"` | 只允许访问名称以该非空前缀开头的板块，按 ID 操作也受限 |
| `writable` | boolean | `false` | 设为 `true` 才能创建、修改或删除范围内的板块 |

**权限由本机调用方共享。** Agent 不按 Host 或 Origin 授权，任何能访问它的网页或程序都可重新初始化和修改权限。请只在可信页面输入凭据，按需开启写入。

### 同花顺

**账号密码初始化**。登录成功后 Agent 在本机加密保存 Cookie。仅 `rememberPassword: true` 保存账号密码，用于 Cookie 失效后自动续登。

```http
POST http://127.0.0.1:17654/v1/sector
{"target":"ths","action":"initialize","username":"<账号>","password":"<密码>","rememberPassword":false,"prefix":"LK","writable":true}

{"target":"ths","authenticated":true,"bindingId":"<当前绑定>"}
```

**Cookie 初始化**。已有 Cookie 时可直接传入包含 `userid` 的请求头值。验证成功后清除旧账号密码。

```http
POST http://127.0.0.1:17654/v1/sector
{"target":"ths","action":"initialize","cookie":"userid=<用户ID>; <其他会话字段>"}

{"target":"ths","authenticated":true,"bindingId":"<当前绑定>"}
```

同花顺的 `initialize`、`list` 和 `get` 返回 `bindingId`。直接用 HTTP 写入时，将它作为 `expectedBindingId` 传回。同一 SDK 实例会自动携带绑定。切换账号或权限后，先重新核对写入目标。

### 通达信

**设置安装目录**。传入包含 `T0002\blocknew` 的安装根目录。省略 `path` 或传 `""` 会清除指定目录并跟随当前联动地址。两者都不可用时返回 `authenticated: false`。

```http
POST http://127.0.0.1:17654/v1/sector
{"target":"tdx","action":"initialize","path":"D:\\new_tdx","prefix":"LK","writable":true}

{"target":"tdx","authenticated":true}
```

`verificationScope: "disk"` 表示已核对磁盘文件。新建、改名或删除后，桌面可能需要重启才会刷新。通达信文件只保存沪、深、京市场和代码，精确回迁时需另行核对同花顺细分市场标识。

### 通用操作

以下示例使用同一个板块接口，每组依次列出请求体和响应。按名称或 ID 定位时二选一，重名时使用 ID。

**查询认证状态**

```http
{"target":"ths","action":"authState"}

{"target":"ths","authenticated":true}
```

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

板块请求被拒绝时返回 HTTP 400，例如 `{"error":"sector_read_only"}`。遇到 `sector_busy` 时等待当前请求完成。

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
  import { createWebLinker } from "https://cdn.jsdelivr.net/npm/tdx-ths-linker@0.2.6/dist/index.mjs";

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
