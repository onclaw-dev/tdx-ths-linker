export type LinkerTarget = "tdx" | "ths";
export type LinkerHealth =
  | "idle"
  | "initializing"
  | "ready"
  | "degraded"
  | "unavailable";
export type LinkerLicenseState = "unaccepted" | "accepted";
export type LinkerActivityState = "hot" | "warm" | "cool" | "cold";
export interface LinkerEndpointState {
  name: LinkerTarget;
  code: string;
  health: LinkerHealth;
  lastError: string;
  updatedAt: number;
  lastScanAt: number;
  lastResolvedOffset: number;
  available: boolean;
  usingFallback: boolean;
  directRead: boolean;
  pid: number;
}

export interface LinkerRuntimeState {
  initialized: boolean;
  isSupported: boolean;
  active: boolean;
  lastActivityAt: number;
  activityState: LinkerActivityState;
  stateGeneration: number;
  stale: boolean;
  refreshedAt: number;
  runtimeHealth: LinkerHealth;
  licenseState: LinkerLicenseState;
  message: string;
  ths: LinkerEndpointState;
  tdx: LinkerEndpointState;
}

export interface LinkerInitResult {
  ok: boolean;
  licenseState: LinkerLicenseState;
  message: string;
  runtimeHealth: LinkerHealth;
}

export interface LinkerCommandResult {
  ok: boolean;
  accepted: boolean;
  status: string;
  target: LinkerTarget;
  code: string;
  clientId: string;
  requestId: string;
  message: string;
}

export interface LinkerPreparedConnection {
  launchUrl: string;
  origin: string;
  protocolVersion: 1;
}

export interface LinkerConnectionResult {
  ok: boolean;
  status: "connected" | "agent_unavailable" | "protocol_mismatch" | "pairing_failed";
  message: string;
  agentVersion?: string;
  writableTargets?: LinkerTarget[];
}

export type SectorInitialization = {
  /** Only groups whose names start with this prefix are accessible. Defaults to "LK". */
  prefix?: string;
  /** Allow changes within the prefix. Defaults to false on every initialization. */
  writable?: boolean;
} & (
  | { target: "tdx"; path?: string }
  | { target: "ths"; username: string; password: string; rememberPassword?: boolean; cookie?: never }
  | { target: "ths"; cookie: string; username?: never; password?: never; rememberPassword?: never }
);
export interface SectorAuthState { target: LinkerTarget; authenticated: boolean }
export interface Sector { id: string; name: string }
export interface SectorSelector { expectedBindingId?: string; target: LinkerTarget; id?: string; name?: string }
export interface SectorUpdate extends SectorSelector {
  mode: "add" | "remove" | "replace" | "clear";
  codes?: readonly string[];
  createIfMissing?: boolean;
}
export interface SectorResult extends Sector {
  bindingId?: string;
  target: LinkerTarget;
  verified: boolean;
  created: boolean;
  verificationScope?: "disk";
  warning?: string;
}
export interface SectorUpdateResult extends SectorResult {
  mode: SectorUpdate["mode"];
  requested: number;
  added: number;
  removed: number;
  unchanged: number;
  total: number;
  failed: string[];
}

export interface OnclawClient {
  initializeSector: (input: SectorInitialization) => Promise<SectorAuthState & { bindingId?: string }>;
  getSectorAuthState: (target: LinkerTarget) => Promise<SectorAuthState>;
  listSectors: (target: LinkerTarget) => Promise<{target: LinkerTarget; sectors: Sector[]; bindingId?: string; verificationScope?: "disk"}>;
  getSector: (selector: SectorSelector) => Promise<SectorResult & { codes: string[] }>;
  createSector: (input: {target: LinkerTarget; name: string; expectedBindingId?: string}) => Promise<SectorResult>;
  renameSector: (input: SectorSelector & {newName: string}) => Promise<SectorResult>;
  deleteSector: (selector: SectorSelector) => Promise<SectorResult>;
  updateSector: (input: SectorUpdate) => Promise<SectorUpdateResult>;
  readonly transport: "agent";
  prepareConnection?: () => LinkerPreparedConnection;
  openAgent?: (prepared: LinkerPreparedConnection) => void;
  connect?: (prepared: LinkerPreparedConnection) => Promise<LinkerConnectionResult>;
  initialize: (licenseAccepted: boolean) => Promise<LinkerInitResult>;
  getState: () => Promise<LinkerRuntimeState>;
  setCode: (target: LinkerTarget, code: string) => Promise<LinkerCommandResult>;
}
