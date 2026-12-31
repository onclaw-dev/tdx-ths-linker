#!/usr/bin/env node

import { runCli } from "./cli";
import { createAgentClient } from "./agent";
import { ensureAgent } from "./runtime";

const exitCode = await runCli(process.argv.slice(2), {
  readInput: async () => {
    if (process.stdin.isTTY) throw new Error("Pipe initialization JSON via stdin");
    process.stdin.setEncoding("utf8");
    let input = "";
    for await (const chunk of process.stdin) {
      input += chunk;
      if (input.length > 65536) throw new Error("Input too large");
    }
    return input;
  },
  clientFactory: async () => {
    await ensureAgent();
    return createAgentClient({ clientId: `cli-${process.pid}` });
  },
  version: "0.2.7",
});
process.exitCode = exitCode;
