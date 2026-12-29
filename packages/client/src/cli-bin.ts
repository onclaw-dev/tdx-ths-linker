#!/usr/bin/env node

import { runCli } from "./cli";
import { createAgentClient } from "./agent";
import { ensureAgent } from "./runtime";

const exitCode = await runCli(process.argv.slice(2), {
  clientFactory: async () => {
    await ensureAgent();
    return createAgentClient({ clientId: `cli-${process.pid}` });
  },
  version: "0.2.5",
});
process.exitCode = exitCode;
