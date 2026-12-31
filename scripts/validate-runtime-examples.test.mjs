import assert from "node:assert/strict";
import { readdir, readFile } from "node:fs/promises";
import test from "node:test";

const read = (path) => readFile(new URL(`../${path}`, import.meta.url), "utf8");

test("Python example uses the Agent HTTP client without a native binding", async () => {
  const [source, readme, client] = await Promise.all([
    read("examples/python/basic.py"),
    read("README.md"),
    read("python/src/tdx_ths_linker/client.py"),
  ]);
  assert.match(source, /from tdx_ths_linker import Client/);
  assert.match(readme, /py -m pip install tdx-ths-linker/);
  assert.match(readme, /裸 Agent/);
  assert.match(readme, /不运行安装程序或写入注册表/);
  assert.match(client, /\/v1\/state/);
  assert.doesNotMatch(client, /ctypes|\.dll|_native/);
});

test("Electron example isolates Agent HTTP access in its main process", async () => {
  const [main, preload, html, manifest] = await Promise.all([
    read("examples/electron/main.mjs"),
    read("examples/electron/preload.cjs"),
    read("examples/electron/index.html"),
    read("examples/electron/package.json"),
  ]);
  assert.match(main, /createAgentClient/);
  assert.match(main, /ensureAgent/);
  assert.match(main, /tdx-ths-linker\/runtime/);
  assert.match(main, /createStockLinkRuntime/);
  assert.doesNotMatch(main, /\.node|createRequire/);
  assert.match(main, /contextIsolation: true/);
  assert.match(main, /nodeIntegration: false/);
  assert.match(main, /sandbox: true/);
  assert.match(preload, /contextBridge\.exposeInMainWorld/);
  assert.doesNotMatch(preload, /tdx-ths-linker\.node/);
  assert.doesNotMatch(html, /require\s*\(/);
  assert.equal(JSON.parse(manifest).dependencies["tdx-ths-linker"], "0.2.7");
});

test("DeepSeek Harness example uses a portable Skill and the npm JSON CLI", async () => {
  const [readme, prompts, skill, driver] = await Promise.all([
    read("README.md"),
    read("examples/deepseek-harness/example-prompts.md"),
    read("skills/tdx-ths-linker/SKILL.md"),
    read("skills/tdx-ths-linker/references/driver-contract.md"),
  ]);
  assert.match(readme, /\.agents\\skills/);
  assert.match(readme, /npm install tdx-ths-linker/);
  assert.match(readme, /npm 和 Python 包内嵌裸 Agent/);
  assert.match(readme, /npx --no-install tdx-ths-linker --json state/);
  assert.match(readme, /--target tdx/);
  assert.match(readme, /--target ths/);
  assert.doesNotMatch([readme, skill, driver].join("\n"), /--wait|data\.confirmed|--poll-interval/);
  assert.doesNotMatch([readme, prompts, skill, driver].join("\n"), /--accept-license|TDX_THS_LINKER_LICENSE_ACCEPTED/);
  assert.doesNotMatch(readme, /[A-Z]:\\Users\\/i);
  assert.doesNotMatch(prompts, /[A-Z]:\\Users\\/i);
  assert.match(skill, /npx --no-install tdx-ths-linker/);
  assert.match(driver, /npx --no-install tdx-ths-linker/);
  assert.doesNotMatch(`${skill}\n${driver}`, /[A-Z]:\\Users\\/i);
});

test("every platform has installation and invocation commands in the root guide", async () => {
  const guide = await read("README.md");
  const sections = guide.split(/^## /m).slice(1);
  const platforms = [
    ["Python", "py -m pip install tdx-ths-linker", "client.set_code(", "tdx-ths-linker-python --json set"],
    ["Python", "py -m pip install requests", "Invoke-RestMethod"],
    ["npm", "npm install tdx-ths-linker", "client.setCode(", "npx --no-install tdx-ths-linker --json set"],
    ["npm", "npm --prefix .\\examples\\electron install", "npm --prefix .\\examples\\electron start"],
    ["Web", "Invoke-WebRequest", "web.connect("],
    ["Skill", "Copy-Item", "请使用 tdx-ths-linker"],
  ];
  for (const [name, install, ...commands] of platforms) {
    const section = sections.find((text) => text.split(/\r?\n/, 1)[0] === name);
    assert.ok(section?.includes(install), `Missing installation for ${name}`);
    for (const command of commands) {
      assert.ok(section.indexOf(command) > section.indexOf(install), `Missing ${command} after ${install}`);
    }
  }
});

test("the API table and HTTP examples cover each route and sector action", async () => {
  const guide = (await read("README.md")).replaceAll("\r\n", "\n");
  const table = guide.split("## 联动")[0];
  assert.ok(table.includes("| 接口 | 描述 | 参数 | 返回结果 |"));
  const routes = ["GET /v1/health", "POST /v1/initialize", "GET /v1/state", "POST /v1/set-code"];
  const actions = ["initialize", "authState", "list", "get", "create", "update", "rename", "delete"];
  const seen = new Set();
  assert.ok(table.includes("POST /v1/sector"));
  for (const [, block] of guide.matchAll(/```http\n([\s\S]*?)\n```/g)) {
    const [request, response] = block.split("\n\n");
    const result = JSON.parse(response);
    const [line, ...body] = request.split("\n");
    const route = line.startsWith("{") ? "POST /v1/sector" : line.replace("http://127.0.0.1:17654", "");
    if (route.startsWith("POST ")) {
      const input = JSON.parse(line.startsWith("{") ? request : body.join("\n"));
      if (route === "POST /v1/sector") {
        assert.equal(input.target, result.target);
        seen.add(input.action);
        continue;
      }
    }
    seen.add(route);
  }
  for (const key of [...routes, ...actions]) {
    assert.ok(table.includes('`' + key + '`'), `Missing table entry for ${key}`);
    assert.ok(seen.has(key), `Missing HTTP example for ${key}`);
  }
});

test("the single project guide links directly to runnable examples and the Skill", async () => {
  const guide = await read("README.md");
  const targets = [...guide.matchAll(/\]\(https:\/\/github\.com\/onclaw-dev\/tdx-ths-linker\/(?:blob|tree)\/main\/([^)]+)\)/g)]
    .map((match) => match[1]);
  for (const target of [
    "examples/web-quickstart/index.html",
    "examples/node/basic.mjs",
    "examples/python/basic.py",
    "examples/python/http_client.py",
    "examples/electron",
    "examples/deepseek-harness/example-prompts.md",
    "skills/tdx-ths-linker",
  ]) assert.ok(targets.includes(target), `missing link to ${target}`);
  for (const target of targets) {
    const entry = target.endsWith("/electron") ? "/main.mjs" :
      target.startsWith("skills/") ? "/SKILL.md" : "";
    assert.ok((await read(target + entry)).trim());
  }
  assert.doesNotMatch(guide, /(?:docs\/|examples\/[^/]+\/README\.md)/);
  const node = await read("examples/node/basic.mjs");
  assert.match(node, /await ensureAgent\(\)/);
  assert.match(node, /await client\.initialize\(true\)/);
  assert.match(node, /await client\.getState\(\)/);
});

test("examples do not contain native product binaries", async () => {
  const root = new URL("../examples/", import.meta.url);
  const pending = [root];
  const forbidden = [];
  while (pending.length) {
    const directory = pending.pop();
    for (const entry of await readdir(directory, { withFileTypes: true })) {
      const child = new URL(entry.name + (entry.isDirectory() ? "/" : ""), directory);
      if (entry.isDirectory()) pending.push(child);
      else if (/\.(?:dll|exe|node)$/i.test(entry.name)) forbidden.push(child.pathname);
    }
  }
  assert.deepEqual(forbidden, []);
});
