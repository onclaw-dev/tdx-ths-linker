---
name: tdx-ths-linker
description: Manage named TDX/THS custom groups and bulk security lists, inspect TDX/THS desktop state and explicitly link one or both applications to a user-provided security code through the installed tdx-ths-linker driver. Use for TDX/THS diagnostics, current-code reads, or requested desktop code changes; do not use for market quotes or stock recommendations.
---

# TDX THS Linker

Use the locally installed npm `tdx-ths-linker` CLI as the only operational boundary. Every command goes through the single installed Windows Agent over loopback HTTP.

## Prerequisites

- Confirm the command exists with `npx --no-install tdx-ths-linker --version`.
- If it is missing, report that the user can install it in the current project with `npm install tdx-ths-linker`; do not install it without authorization.

## Workflow

For diagnostics or a read-only request, run:

```powershell
npx --no-install tdx-ths-linker --json doctor
npx --no-install tdx-ths-linker --json state
```

For a desktop code write, require a user-provided code and an explicit target. Accept six ASCII digits, 1A0001 or 1B0688 for all targets. Pass board codes unchanged. For THS alone also accept uppercase 1A or 1B followed by four ASCII digits. Treat “联动”, “双端”, or “both” as both endpoints only when the user clearly requests it.

```powershell
npx --no-install tdx-ths-linker --json set 600825 --target tdx
npx --no-install tdx-ths-linker --json set 600825 --target ths
```

Report whether each requested target accepted the submission using `data.commands.<target>.accepted`. Name unavailable or rejected targets. Use `state` separately when the user asks what is displayed.

Never guess a stock code, convert a stock name into a code without the user's confirmation, or claim that command acceptance means the desktop application has switched.

For custom groups use the sector commands in the driver contract. Require one explicit target, a group name or ID for edits, and user-authorized codes and operation. Use add for an explicit append and replace only for an explicit overwrite. Never infer clear or delete from an empty result. Report verification and partial differences. Do not request credentials or change Agent configuration.

Read [references/driver-contract.md](references/driver-contract.md) when interpreting JSON, exit codes, or integrating the driver into another harness.
