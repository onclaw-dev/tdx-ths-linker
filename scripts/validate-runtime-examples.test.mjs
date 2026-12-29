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
  assert.equal(JSON.parse(manifest).dependencies["tdx-ths-linker"], "0.2.5");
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
  const sections = guide.split(/^### /m).slice(1);
  const platforms = {
    Web: ["Invoke-WebRequest", "web.connect("],
    "Node.js": ["npm install tdx-ths-linker", "client.setCode("],
    "npm CLI": ["npm install tdx-ths-linker", "npx --no-install tdx-ths-linker --json set"],
    Python: ["py -m pip install tdx-ths-linker", "client.set_code("],
    "Python CLI": ["py -m pip install tdx-ths-linker", "tdx-ths-linker-python --json set"],
    HTTP: ["py -m pip install requests", "Invoke-RestMethod"],
    Electron: ["npm --prefix .\\examples\\electron install", "npm --prefix .\\examples\\electron start"],
    "DeepSeek Harness": ["Copy-Item", "请使用 tdx-ths-linker"],
  };
  for (const [name, [install, invoke]] of Object.entries(platforms)) {
    const section = sections.find((text) => text.split(/\r?\n/, 1)[0] === name);
    assert.ok(section?.includes(install), `Missing installation for ${name}`);
    assert.ok(section.indexOf(invoke) > section.indexOf(install), `Missing invocation for ${name}`);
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
