# Driver contract v1

## Commands

```text
npx --no-install tdx-ths-linker [--json] doctor
npx --no-install tdx-ths-linker [--json] state
npx --no-install tdx-ths-linker [--json] set CODE --target tdx|ths|both
```

Install the npm package in the current project before invoking it. Commands reuse the single loopback Agent, prefer a registered Web installation, or directly start the packaged bare Agent without registry changes. `CODE` accepts six ASCII digits, 1A0001 or 1B0688. THS alone accepts other uppercase 1A or 1B codes ending in four ASCII digits. TDX reads these two indices as 000001 and 000688, which also identify Shenzhen stocks. Pass board codes unchanged. ETF support is limited to TDX.

## Custom groups

```text
npx --no-install tdx-ths-linker --json sector auth-state --target tdx
npx --no-install tdx-ths-linker --json sector list --target tdx
npx --no-install tdx-ths-linker --json sector get --target tdx --name LK观察
npx --no-install tdx-ths-linker --json sector update --target tdx --name LK观察 --mode add --codes 600000,000001 --create-if-missing
```

Use tdx or ths. Select by --id for ambiguous names. Modes add, replace and remove require 1–1000 six-digit codes. Use --create-if-missing only for add or replace by name. Clear requires --mode clear without codes. Other actions are create by name, delete and TDX rename with --new-name. Never send a Cookie through this driver. Read data.verified and report actual counts. Exit 4 with sector_partial carries differences in error.details.failed. Re-read after timeouts before attempting another write.

When verificationScope is disk, report only the file result. A tdx_catalog_reload_unverified warning means the running desktop may still show its cached group list. Prefer an existing named group for updates during a session. Never restart the desktop or retry a creation solely because the group is missing from the UI.

## JSON envelope

Success:

```json
{
  "schemaVersion": 1,
  "ok": true,
  "command": "state",
  "data": {}
}
```

Failure:

```json
{
  "schemaVersion": 1,
  "ok": false,
  "command": "set",
  "error": {
    "code": "command_rejected",
    "message": "One or more targets rejected the command",
    "details": {}
  }
}
```

In JSON mode stdout contains exactly one envelope. Do not parse human-readable output.

## Exit codes

| Code | Meaning |
| --- | --- |
| `0` | Success |
| `2` | Invalid usage or configuration |
| `3` | Requested target unavailable |
| `4` | Native command rejected |
| `6` | Unsupported platform, Agent launch, connection, or initialization failure |
| `10` | Unexpected driver failure |

## Submission results

For both TDX and THS groups, read the authorized scope first. Preserve the returned
`bindingId` with the plan and supply `--expected-binding-id` on each mutation.
Stop on a missing or changed binding. Never attach a fresh binding to an old plan.
Check each target serially with sector auth-state after startup. If data.status is unavailable, keep cached results read-only and retry later. For unconfigured, login_required or interaction_required, ask the user to configure the target in their own application. Never clear or replace a session on detection failure.
Never collect credentials, change settings or automatically replay uncertain writes.

- Check `data.commands.<target>.accepted` for each requested target.
- The Agent merges submissions independently for each target during a 300 ms window.
- Acceptance does not establish what the desktop displays. Use `state` for a separate observation.
