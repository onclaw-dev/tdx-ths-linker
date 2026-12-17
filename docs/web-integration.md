# Web 快速接入

Web 接入不需要登录、后端票据或短期 session。npm 包负责 Windows 检查、自定义协议唤醒、loopback 重试、初始化和安装恢复；本机 Agent 负责与 TDX、THS 交互。

## 生产接入

```bash
npm install tdx-ths-linker
```

```ts
import { createStockLinkRuntime, createWebLinker } from "tdx-ths-linker";

const web = createWebLinker({
  // 可选：固定版本地址、镜像或企业分发地址。
  // installerUrl: "https://example.com/onclaw-tdx-ths-setup-win-x64.exe",
});

connectButton.addEventListener("click", () => {
  // connect() 不是 async 函数包装：它会在首次异步边界前同步唤起协议。
  const pending = web.connect({ licenseAccepted: licenseCheckbox.checked });
  pending.then(async (result) => {
    if (result.status === "installer_required") {
      installerLink.href = result.installerUrl;
      installerLink.hidden = false;
      return;
    }
    if (!result.ok) throw new Error(result.message);

    const runtime = createStockLinkRuntime({
      client: web.client,
      mode: "ths-to-tdx",
      onState: console.log,
      onError: console.error,
    });
    runtime.start();
  });
});
```

可从 HTTPS、HTTP、localhost 或直接双击的 `file://` 页面发起。应把 `connect()` 直接放在用户点击处理函数中，以便浏览器允许打开外部协议。浏览器没有可靠的“协议是否已安装”查询接口，因此连接失败只能表示当前无法访问 Agent；UI 应提供安装器链接和安装后的重试按钮。

协议激活只启动或复用 Agent，不授予或记录 Origin。loopback API 对所有调用方开放，`health`、`state` 和 `set-code` 均不按 `Host`/`Origin` 授权；客户端仍为每个实例和写请求生成 `clientId`/`requestId`，用于归属与幂等而非认证。

## 自动联动语义

`createStockLinkRuntime()` 支持：

- `off`：关闭轮询；
- `read-only`：只读取并上报状态；
- `ths-to-tdx`：仅把 THS 后续变化转发给 TDX；
- `tdx-to-ths`：仅把 TDX 后续变化转发给 THS。

开启方向、切换方向或来源软件恢复后的第一次有效读数只建立基线，不写入目标端。只有随后发生的代码变化才会转发；目标端已经是相同代码时也不会重复写入。项目不默认提供双向联动，避免反馈循环和启动覆盖。

Agent 对每个目标执行 300 ms 最终值合并：来自网页、CLI、Node、Electron 或 Harness 的首个突发写入只打开窗口，不立即调用原生设置；窗口内的新请求替换待派发值，窗口到期后仅派发最终 generation。任意目标代码变化、恢复可读或消费最终设置值都会重置双端共享的 10 分钟活跃期限，两端进入 300 ms 活跃轮询；期限结束后仍保持 10 s 低频读取，状态请求本身不续期。Agent 会关闭超过内部收发期限的不完整 loopback 连接，单个异常页面不会长期阻塞后续 API 请求。

## 一文件示例

[`examples/web-quickstart/index.html`](../examples/web-quickstart/index.html) 使用固定版本的 jsDelivr ESM 地址。下载后可直接双击运行，也可用本地服务器验证：

```powershell
py -m http.server 8080 --directory examples/web-quickstart
```

直接打开 `file:///.../index.html`，或打开 `http://localhost:8080`。CDN 方式只用于快速示例；生产项目应通过 npm 锁定依赖并由 bundler 构建。

## 安装器与权限恢复

默认安装地址指向 GitHub Release 的 `latest/download/onclaw-tdx-ths-setup-win-x64.exe`，可通过 `installerUrl` 覆盖。正式 Release 不再提供独立便携 EXE/ZIP，安装器负责固定路径、协议注册、修复和卸载。

浏览器从任意页面环境访问 loopback 时都可能请求本地网络权限。客户端请求会声明 `targetAddressSpace: "loopback"`；若浏览器明确报告拒绝，连接结果为 `local_network_denied`，宿主应提示用户恢复页面的本地网络权限。开放 CORS 不会绕过该浏览器决定。
