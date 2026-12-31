import assert from "node:assert/strict";
import test from "node:test";

import { CLI_EXIT, runCli } from "../dist/cli.mjs";

const endpoint = (name, code, available = true) => ({
  name,
  code,
  health: available ? "ready" : "unavailable",
  lastError: "",
  updatedAt: 0,
  lastScanAt: 0,
  lastResolvedOffset: 0,
  available,
  usingFallback: false,
  directRead: true,
  pid: available ? 1 : 0,
});

const state = (tdx = "000001", ths = "600000") => ({
  initialized: true,
  isSupported: true,
  runtimeHealth: "ready",
  licenseState: "accepted",
  message: "ready",
  tdx: endpoint("tdx", tdx),
  ths: endpoint("ths", ths),
});

const run = async (argv, states = [state()]) => {
  const output = [];
  const writes = [];
  let index = 0;
  let clock = 0;
  const client = {
    transport: "agent",
    initialize: async (accepted) => ({ ok: accepted, licenseState: accepted ? "accepted" : "unaccepted", message: accepted ? "ready" : "license", runtimeHealth: accepted ? "ready" : "unavailable" }),
    getState: async () => states[Math.min(index++, states.length - 1)],
    setCode: async (target, code) => {
      writes.push([target, code]);
      const requestId = `request-${writes.length}`;
      return { ok: true, accepted: true, status: "accepted", target, code,
        clientId: "cli-test", requestId, message: "accepted" };
    },
  };
  const exitCode = await runCli(argv, {
    clientFactory: () => client,
    stdout: (value) => output.push(value),
    stderr: (value) => output.push(value),
    now: () => clock,
    sleep: async (milliseconds) => { clock += milliseconds; },
    version: "test",
  });
  return { exitCode, envelope: output.length ? JSON.parse(output.at(-1)) : undefined, writes, reads: index };
};

test("Verified Shanghai indices support TDX, THS and both", async () => {
  for (const code of ["1A0001", "1B0688"]) {
    const result = await run(["--json", "set", code, "--target", "ths"]);
    assert.equal(result.exitCode, CLI_EXIT.ok);
    assert.deepEqual(result.writes, [["ths", code]]);
  }
  const tdx = await run(["--json", "set", "1A0001", "--target", "tdx"]);
  assert.deepEqual(tdx.writes, [["tdx", "1A0001"]]);
  const both = await run(["--json", "set", "1B0688", "--target", "both"]);
  assert.deepEqual(both.writes, [["tdx", "1B0688"], ["ths", "1B0688"]]);
  for (const [target, code] of [["tdx", "1B0008"], ["both", "1B0008"], ["ths", "1C0001"], ["ths", "1A000X"]]) {
    const result = await run(["--json", "set", code, "--target", target]);
    assert.equal(result.exitCode, CLI_EXIT.usage);
    assert.deepEqual(result.writes, []);
  }
});

test("CLI doctor works without a flag and still accepts legacy invocations", async () => {
  const direct = await run(["--json", "doctor"]);
  const legacy = await run(["--json", "--accept-license", "doctor"]);
  assert.equal(direct.exitCode, CLI_EXIT.ok);
  assert.equal(direct.envelope.data.initialize.ok, true);
  assert.deepEqual(legacy, direct);
  assert.deepEqual(direct.writes, []);
});

test("CLI state emits one schema-versioned JSON envelope", async () => {
  const result = await run(["--json", "state"]);
  assert.equal(result.exitCode, CLI_EXIT.ok);
  assert.equal(result.envelope.schemaVersion, 1);
  assert.equal(result.envelope.command, "state");
  assert.equal(result.envelope.data.tdx.code, "000001");
  assert.equal(result.envelope.data.ths.code, "600000");
});

test("CLI returns both submissions without polling for a changed code", async () => {
  const result = await run(["--json", "set", "600825", "--target", "both"]);
  assert.equal(result.exitCode, CLI_EXIT.ok);
  assert.equal(result.reads, 1);
  assert.deepEqual(Object.keys(result.envelope.data).sort(), ["code", "commands", "targets"]);
  assert.deepEqual(result.writes, [["tdx", "600825"], ["ths", "600825"]]);
  assert.equal(result.envelope.data.commands.ths.accepted, true);
});

test("CLI rejects obsolete wait options before sending a command", async () => {
  for (const option of ["--wait", "--timeout", "--poll-interval"]) {
    const result = await run(["--json", "set", "600825", "--target", "tdx", option]);
    assert.equal(result.exitCode, CLI_EXIT.usage);
    assert.equal(result.envelope.error.code, "invalid_usage");
    assert.deepEqual(result.writes, []);
    assert.equal(result.reads, 0);
  }
});
