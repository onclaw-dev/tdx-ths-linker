import type { LinkerRuntimeState, LinkerTarget, OnclawClient, SectorInitialization, SectorUpdate } from "./contracts";
import { validSetCode } from "./market-codes";

export const CLI_SCHEMA_VERSION = 1;
export const CLI_EXIT = {
  ok: 0,
  usage: 2,
  unavailable: 3,
  rejected: 4,
  agent: 6,
  unexpected: 10,
} as const;

interface CliDependencies {
  readInput?: () => Promise<string>;
  clientFactory: () => OnclawClient | Promise<OnclawClient>;
  stdout?: (value: string) => void;
  stderr?: (value: string) => void;
  sleep?: (milliseconds: number) => Promise<void>;
  now?: () => number;
  version?: string;
  platform?: string;
  architecture?: string;
}

interface ParsedArguments {
  command: "doctor" | "state" | "set" | "version" | "sector";
  sector?: (client: OnclawClient, readInput?: CliDependencies["readInput"]) => Promise<unknown>;
  json: boolean;
  code?: string;
  target?: LinkerTarget | "both";
}

class CliError extends Error {
  constructor(
    readonly exitCode: number,
    readonly code: string,
    message: string,
    readonly details?: unknown,
  ) {
    super(message);
  }
}

function parseSector(argv: string[]): ParsedArguments["sector"] {
  const usage = (message: string): never => { throw new CliError(CLI_EXIT.usage, "invalid_usage", message); };
  const [action, ...args] = argv.filter(value => value !== "--json");
  const fields = new Map<string,string>();
  for (let i = 0; i < args.length; i++) {
    const key = args[i];
    const value = key === "--create-if-missing" ? "true" : args[++i];
    if (!value || value.startsWith("--") || fields.has(key)) usage("Invalid option " + key);
    fields.set(key, value);
  }
  const take = (key: string) => {
    const value = fields.get(key);
    fields.delete(key);
    return value;
  };
  const target = take("--target");
  if (target !== "tdx" && target !== "ths") return usage("Expected --target tdx|ths");
  let run: NonNullable<ParsedArguments["sector"]>;
  if (action === "auth-state") run = c => c.getSectorAuthState(target);
  else if (action === "initialize") run = async (c, readInput) => {
    let input;
    try {
      if (!readInput) throw new Error();
      input = JSON.parse(await readInput());
      if (!input || typeof input !== "object" || Array.isArray(input) || "target" in input || "action" in input)
        throw new Error();
    } catch {
      throw new Error("Expected a JSON object on stdin without target");
    }
    return c.initializeSector({ ...input, target } as SectorInitialization);
  };
  else if (action === "list") run = c => c.listSectors(target);
  else {
    const name = take("--name"), id = take("--id");
    if (!!name === !!id) return usage("Specify --name or --id");
    const expectedBindingId = action !== "get" ? take("--expected-binding-id") : undefined;
    const selector = { expectedBindingId, target: target as LinkerTarget, name, id };
    if (action === "get") run = c => c.getSector(selector);
    else if (action === "delete") run = c => c.deleteSector(selector);
    else if (action === "create" && name) run = c => c.createSector({target, name, expectedBindingId});
    else if (action === "rename") {
      const newName = take("--new-name");
      if (!newName) return usage("Missing --new-name");
      run = c => c.renameSector({...selector,newName});
    } else if (action === "update") {
      const mode = take("--mode");
      const codes = take("--codes")?.split(",");
      const createIfMissing = !!take("--create-if-missing");
      if (!mode || !["add","remove","replace","clear"].includes(mode) ||
          (mode === "clear" ? !!codes : !codes?.every(code => /^[0-9]{6}$/.test(code))))
        return usage("Expected --mode add|remove|replace with --codes or --mode clear");
      run = c => c.updateSector({...selector, mode: mode as SectorUpdate["mode"], codes, createIfMissing});
    } else return usage("Invalid sector action");
  }
  if (fields.size) return usage("Unexpected sector options");
  return run;
}

function parseArguments(argv: string[]): ParsedArguments {
  if (argv.includes("--version")) {
    return { command: "version", json: false };
  }
  const sectorAt = argv.findIndex(value => value !== "--json");
  if (argv[sectorAt] === "sector") {
    return { command: "sector", json: argv.includes("--json"), sector: parseSector(argv.slice(sectorAt+1)) };
  }
  const commandAt = argv.findIndex((value) => value === "doctor" || value === "state" || value === "set");
  if (commandAt < 0) throw new CliError(CLI_EXIT.usage, "invalid_usage", "command must be doctor, state, set, or sector");
  const command = argv[commandAt] as ParsedArguments["command"];
  const parsed: ParsedArguments = {
    command,
    json: argv.includes("--json"),
  };
  if (command === "set") parsed.code = argv[commandAt + 1];

  for (let index = 0; index < argv.length; index += 1) {
    const value = argv[index];
    if (value === "--target") parsed.target = argv[++index] as ParsedArguments["target"];
    else if (value.startsWith("-") && value !== "--json" && value !== "--accept-license")
      throw new CliError(CLI_EXIT.usage, "invalid_usage", `Unknown option: ${value}`);
  }
  if (command === "set") {
    if (!parsed.target || !["tdx", "ths", "both"].includes(parsed.target)) throw new CliError(CLI_EXIT.usage, "invalid_usage", "set requires --target tdx|ths|both");
    if (!parsed.code || !validSetCode(parsed.target, parsed.code))
      throw new CliError(CLI_EXIT.usage, "invalid_usage", "Use six ASCII digits, 1A0001 or 1B0688. THS also accepts 1A/1B plus four digits.");
  }
  return parsed;
}

const targetsFor = (target: LinkerTarget | "both"): LinkerTarget[] => target === "both" ? ["tdx", "ths"] : [target];

const safeEndpoint = (state: LinkerRuntimeState, target: LinkerTarget) => ({
  name: target,
  code: state[target].code,
  health: state[target].health,
  available: state[target].available,
  lastError: state[target].lastError,
});

export async function runCli(argv: string[], dependencies: CliDependencies): Promise<number> {
  const stdout = dependencies.stdout ?? console.log;
  const stderr = dependencies.stderr ?? console.error;
  const sleep = dependencies.sleep ?? ((milliseconds) => new Promise((resolve) => setTimeout(resolve, milliseconds)));
  const now = dependencies.now ?? Date.now;
  let command = "unknown";
  let jsonMode = argv.includes("--json");
  const emit = (value: unknown, error = false): void => {
    const output = JSON.stringify(value);
    if (jsonMode) stdout(output);
    else (error ? stderr : stdout)(JSON.stringify(value, null, 2));
  };

  try {
    const args = parseArguments(argv);
    command = args.command;
    jsonMode = args.json;
    if (args.command === "version") {
      stdout(`tdx-ths-linker ${dependencies.version ?? "0.0.0"}`);
      return CLI_EXIT.ok;
    }

    let client: OnclawClient;
    try {
      client = await dependencies.clientFactory();
    } catch (error) {
      throw new CliError(CLI_EXIT.agent, "agent_unavailable", error instanceof Error ? error.message : String(error));
    }
    if (args.sector) {
      let data;
      try { data = await args.sector(client, dependencies.readInput); }
      catch (error) {
        const reason = error instanceof Error ? error.message : String(error);
        throw new CliError(CLI_EXIT.agent, /^ths_[a-z_]+$/.test(reason) ? reason : "sector_error", reason);
      }
      if (data && typeof data === "object" && "verified" in data && data.verified === false)
        throw new CliError(CLI_EXIT.rejected, "sector_partial", "Membership differs from request", data);
      emit({ schemaVersion: CLI_SCHEMA_VERSION, ok: true, command, data });
      return CLI_EXIT.ok;
    }
    let initialized;
    try {
      initialized = await client.initialize(true);
    } catch (error) {
      throw new CliError(CLI_EXIT.agent, "initialize_failed", error instanceof Error ? error.message : String(error));
    }
    if (!initialized.ok) throw new CliError(CLI_EXIT.agent, "initialize_failed", initialized.message, initialized);
    const initialDeadline = now() + 5_000;
    let state = await client.getState();
    while (state.runtimeHealth === "initializing" && now() < initialDeadline) {
      await sleep(Math.min(250, initialDeadline - now()));
      state = await client.getState();
    }

    let data: unknown;
    if (args.command === "doctor") {
      data = {
        packageVersion: dependencies.version ?? "0.0.0",
        schemaVersion: CLI_SCHEMA_VERSION,
        platform: dependencies.platform ?? process.platform,
        architecture: dependencies.architecture ?? process.arch,
        initialize: initialized,
        runtime: {
          initialized: state.initialized,
          supported: state.isSupported,
          runtimeHealth: state.runtimeHealth,
          licenseState: state.licenseState,
        },
        endpoints: { tdx: safeEndpoint(state, "tdx"), ths: safeEndpoint(state, "ths") },
      };
    } else if (args.command === "state") {
      data = state;
    } else {
      const targets = targetsFor(args.target!);
      const unavailable = targets.filter((target) => !state[target].available);
      if (unavailable.length) throw new CliError(CLI_EXIT.unavailable, "target_unavailable", "Requested desktop target is unavailable", { targets, state: Object.fromEntries(unavailable.map((target) => [target, safeEndpoint(state, target)])) });
      const commands = Object.fromEntries(await Promise.all(targets.map(async (target) => [target, await client.setCode(target, args.code!)])));
      const rejected = targets.filter((target) => !commands[target].accepted);
      if (rejected.length) throw new CliError(CLI_EXIT.rejected, "command_rejected", "One or more targets rejected the command", { targets: rejected, commands });
      data = { code: args.code, targets, commands };
    }
    emit({ schemaVersion: CLI_SCHEMA_VERSION, ok: true, command, data });
    return CLI_EXIT.ok;
  } catch (error) {
    const failure = error instanceof CliError
      ? error
      : new CliError(CLI_EXIT.unexpected, "unexpected_error", error instanceof Error ? error.message : String(error));
    emit({ schemaVersion: CLI_SCHEMA_VERSION, ok: false, command, error: { code: failure.code, message: failure.message, ...(failure.details === undefined ? {} : { details: failure.details }) } }, true);
    return failure.exitCode;
  }
}
