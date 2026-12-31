import type { LinkerTarget } from "./contracts";

export const tdxIndexCode = (code: string): string | undefined => {
  if (code === "1A0001") return "000001";
  if (code === "1B0688") return "000688";
  return undefined;
};

export const validSetCode = (target: LinkerTarget | "both", code: string): boolean =>
  /^\d{6}$/.test(code) ||
  (target === "ths" ? /^1[AB]\d{4}$/.test(code) : tdxIndexCode(code) !== undefined);
