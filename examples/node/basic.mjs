import { createAgentClient } from "tdx-ths-linker";
import { ensureAgent } from "tdx-ths-linker/runtime";

await ensureAgent();
const client = createAgentClient({ clientId: "node-example" });
await client.initialize(true);
console.log(await client.getState());
