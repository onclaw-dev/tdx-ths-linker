import assert from "node:assert/strict";
import { readFile } from "node:fs/promises";
import test from "node:test";

const workflow = await readFile(new URL("../.github/workflows/python-publish.yml", import.meta.url), "utf8");
const installerScript = await readFile(new URL("../setup/onclaw-tdx-ths-setup.nsi", import.meta.url), "utf8");
const npmPackage = await readFile(new URL("../packages/client/package.json", import.meta.url), "utf8");
const agentSource = await readFile(new URL("../native/agent/main.cpp", import.meta.url), "utf8");
const releaseNotes = await readFile(new URL("../docs/releases/v0.2.3.md", import.meta.url), "utf8");

test("release workflow is triggered only by v-prefixed tag pushes", () => {
  assert.match(workflow, /on:\s*\n\s+push:\s*\n\s+tags:\s*\["v\*"\]/);
  assert.doesNotMatch(workflow, /pull_request:|workflow_dispatch:|branches:/);
});

test("one canonical bare Agent feeds npm, PyPI, and the registered Web installer", () => {
  assert.match(workflow, /build-agent:[\s\S]*?name: canonical-agent-release/);
  assert.match(workflow, /release\/agent\/onclaw-tdx-ths-agent\.exe/);
  assert.match(workflow, /build-npm:[\s\S]*?needs: \[validate-release, build-agent\]/);
  assert.match(workflow, /Inject canonical bare Agent[\s\S]*?packages\/client\/agent\/win-x64/);
  assert.match(workflow, /build-python:[\s\S]*?needs: \[validate-release, build-agent\]/);
  assert.match(workflow, /Inject canonical bare Agent[\s\S]*?python\/src\/tdx_ths_linker\/agent\/win-x64/);
  assert.match(workflow, /publish-cloud:[\s\S]*?name: canonical-agent-release/);
  assert.match(workflow, /rm release-assets\/onclaw-tdx-ths-agent\.exe/);
  assert.match(workflow, /onclaw-tdx-ths-setup-win-x64\.exe/);
  assert.match(workflow, /onclaw-tdx-ths-web-example\.html/);
  assert.match(workflow, /release\/agent\/SHA256SUMS\.txt/);
  assert.doesNotMatch(workflow, /skill-release|build-skill:/);
});

test("obsolete in-process native release channels are absent", () => {
  assert.doesNotMatch(workflow, /build-node:|tdx-ths-linker\.node|\.dll|ONCLAW_BUILD_CAPI/);
  assert.match(workflow, /npm run test:package/);
  assert.match(workflow, /scripts\/validate-python-wheel\.py/);
  assert.match(workflow, /pypa\/gh-action-pypi-publish/);
  assert.doesNotMatch(npmPackage, /postinstall|onclaw-tdx-ths-setup-win-x64\.exe/);
});

test("release builds but never installs or uninstalls the registered Agent", () => {
  assert.doesNotMatch(workflow, /validate-agent-installer\.ps1|Start-Process|--verify-registration|--unregister/);
  assert.match(installerScript, /OnclawTdxThs\.transition\.lock/);
  assert.match(installerScript, /--shutdown/);
  assert.match(installerScript, /--register/);
  assert.match(installerScript, /--verify-health/);
  assert.match(installerScript, /Exec '\"\$INSTDIR\\onclaw-tdx-ths-agent\.exe\"'/);
});

test("installer health probe remains conventional while Agent caller policy is open", () => {
  assert.match(agentSource, /Host: 127\.0\.0\.1:17654\\r\\n/);
  assert.doesNotMatch(agentSource, /Host: 127\.0\.0\.1\\r\\n/);
  assert.match(agentSource, /inet_pton\(AF_INET, "127\.0\.0\.1"/);
  assert.match(agentSource, /Access-Control-Allow-Origin: \*/);
  assert.match(agentSource, /Access-Control-Allow-Private-Network: true/);
  assert.match(agentSource, /"writeAuthorized\\":true/);
  assert.doesNotMatch(agentSource, /Access-Control-Allow-Credentials/);
  assert.doesNotMatch(
    agentSource,
    /SafeOrigin|allowedOrigins|WriteAuthorized|invalid_host|invalid_origin|origin_not_authorized/,
  );
  assert.match(agentSource, /if \(uri\.size\(\) > 2048\) return false/);
  assert.match(agentSource, /queryText\.empty\(\).*queryText\.front\(\) == '&'.*queryText\.back\(\) == '&'/s);
  assert.match(agentSource, /ValidPercentEncoding\(encodedValue\)/);
  assert.match(agentSource, /else if \(key == "origin" && !sawOrigin\)[\s\S]*?sawOrigin = true/);
  assert.match(agentSource, /return sawVersion && version == "1"/);
  assert.match(agentSource, /SafeIdentifier\(clientId\).*SafeIdentifier\(requestId\)/s);
  assert.match(agentSource, /runtime\.Queue\(JsonString\(request\.body, "target"\),[\s\S]*?JsonString\(request\.body, "code"\)/);
});

test("npm and PyPI publication precede cloud deployment", () => {
  assert.match(workflow, /npm publish dist\/npm\/\*\.tgz --access public --tag latest/);
  assert.match(workflow, /publish-cloud:[\s\S]*?needs: \[build-agent, publish-npm, publish-pypi\]/);
  assert.match(workflow, /gh release (?:upload|create)/);
});

test("GitHub Release uses reviewed versioned notes for create and recovery", () => {
  assert.match(workflow, /notes_file="docs\/releases\/\$\{RELEASE_TAG\}\.md"/);
  assert.match(workflow, /test -f "\$notes_file"/);
  assert.match(workflow, /gh release edit[\s\S]*?--notes-file "\$notes_file"/);
  assert.match(workflow, /gh release create[\s\S]*?--notes-file "\$notes_file"[\s\S]*?--verify-tag/);
  assert.doesNotMatch(workflow, /--generate-notes/);
});

test("v0.2.3 notes are bilingual and disclose direct-file trust and upgrade behavior", () => {
  assert.match(releaseNotes, /^<!-- release-version: 0\.2\.3 -->/);
  assert.match(releaseNotes, /\[中文\]\(#中文\) \| \[English\]\(#english\)/);
  for (const heading of [
    "## 中文",
    "### 新增功能",
    "### 问题修复",
    "### 兼容性与升级",
    "## English",
    "### New Features",
    "### Bug Fixes",
    "### Compatibility and Upgrade Notes",
  ]) assert.match(releaseNotes, new RegExp(`^${heading}$`, "m"));
  assert.match(releaseNotes, /file:\/\//);
  assert.match(releaseNotes, /Host.*Origin.*不是授权凭据/s);
  assert.match(releaseNotes, /升级 Windows 安装器与 Web Client\/HTML/);
  assert.match(releaseNotes, /v0\.2\.2\.\.\.v0\.2\.3/);
});
