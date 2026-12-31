import assert from "node:assert/strict";
import { access, readFile } from "node:fs/promises";
import test from "node:test";

const installerUrl = "https://github.com/onclaw-dev/tdx-ths-linker/releases/latest/download/onclaw-tdx-ths-setup-win-x64.exe";
const html = await readFile(new URL("../examples/web-quickstart/index.html", import.meta.url), "utf8");
const readme = await readFile(new URL("../README.md", import.meta.url), "utf8");

test("quickstart uses a pinned npm ESM build and high-level APIs", () => {
  assert.match(html, /cdn\.jsdelivr\.net\/npm\/tdx-ths-linker@0\.2\.7\/dist\/index\.mjs/);
  assert.match(html, /createWebLinker/);
  assert.match(html, /createStockLinkRuntime/);
  assert.ok(html.includes(`const INSTALLER_URL = "${installerUrl}";`));
  assert.match(html, /createWebLinker\(\{ installerUrl: INSTALLER_URL \}\)/);
});

test("quickstart reuses installer consent and demonstrates recovery, writes, and link direction", () => {
  assert.doesNotMatch(html, /id="license"/);
  assert.match(html, /web\.connect\(\{ licenseAccepted: true \}\)/);
  assert.match(html, /https:\/\/github\.com\/onclaw-dev\/tdx-ths-linker/);
  assert.match(html, /开源不易[^<]*Star/);
  assert.match(html, /installer_required/);
  assert.equal(html.match(/id="installer"[^>]*href="([^"]+)"/)?.[1], installerUrl);
  assert.doesNotMatch(html, /id="installer"[^>]*hidden/);
  assert.match(html, /已安装，唤醒并连接/);
  assert.match(html, /id="set-tdx"/);
  assert.match(html, /id="set-ths"/);
  assert.match(html, /submitCode\("tdx"\)/);
  assert.match(html, /submitCode\("ths"\)/);
  assert.doesNotMatch(html, /Promise\.all\(\[web\.client\.setCode/);
  const submit = html.slice(html.indexOf("const submitCode ="), html.indexOf('byId("set-tdx").addEventListener'));
  assert.match(submit, /await web\.client\.setCode\(target, code\)/);
  assert.match(submit, /command\.accepted/);
  assert.doesNotMatch(submit, /getState|setTimeout|while\s*\(/);
  assert.match(html, /ths-to-tdx/);
  assert.match(html, /tdx-to-ths/);
});

test("README links the Web example and the installer used by the page", () => {
  assert.match(html, /直接双击本 HTML/);
  assert.doesNotMatch(html, /不支持直接使用/);
  assert.match(readme, /双击 HTML/);
  assert.match(readme, /examples\/web-quickstart\/index\.html/);
  assert.match(readme, /npm install tdx-ths-linker/);
  const installer = readme.match(/\[Windows 安装包\]\(([^)]+)\)/)[1];
  assert.equal(installer, installerUrl);
});

test("the root preview and installation assets are available", async () => {
  assert.match(readme, /imgs\/preview6\.png/);
  await Promise.all([
    access(new URL("../imgs/icon.png", import.meta.url)),
    access(new URL("../imgs/icon.ico", import.meta.url)),
    ...Array.from({ length: 6 }, (_, index) =>
      access(new URL(`../imgs/preview${index + 1}.png`, import.meta.url))),
  ]);
});

test("Python HTTP example covers activation, initialization, read and optional write", async () => {
  const example = await readFile(new URL("../examples/python/http_client.py", import.meta.url), "utf8");
  assert.match(example, /import requests/);
  assert.match(example, /webbrowser\.open\(activation_url\)/);
  assert.match(example, /onclaw-tdx-ths:\/\/activate\?v=1/);
  assert.match(example, /requests\.post\(/);
  assert.match(example, /writeAuthorized/);
  assert.match(example, /"licenseAccepted": True/);
  assert.match(example, /\/health[\s\S]*\/initialize[\s\S]*\/state[\s\S]*if args.code:[\s\S]*\/set-code/);
  assert.match(example, /"target": args.target/);
  assert.match(example, /"code": args.code/);
  assert.match(example, /"clientId":/);
  assert.match(example, /"requestId":/);
  assert.doesNotMatch(readme, /invalid_host|invalid_origin|origin_not_authorized/);
  assert.match(readme, /不按 Host 或 Origin 授权/);
  assert.match(readme, /accepted: true.*已接受请求.*state/);
});
