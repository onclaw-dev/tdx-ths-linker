import argparse
import json
import sys
from dataclasses import asdict

from . import __version__
from .bootstrap import ensure_agent
from .client import Client


def build_parser():
    parser = argparse.ArgumentParser(prog="tdx-ths-linker-python")
    parser.add_argument("--json", action="store_true")
    parser.add_argument("--accept-license", action="store_true", help=argparse.SUPPRESS)
    parser.add_argument("--version", action="version", version=f"%(prog)s {__version__}")
    commands = parser.add_subparsers(dest="command", required=True)
    commands.add_parser("ensure-agent")
    commands.add_parser("doctor")
    commands.add_parser("state")
    set_parser = commands.add_parser("set")
    set_parser.add_argument("code")
    set_parser.add_argument("--target", choices=("tdx", "ths", "both"), required=True)
    sectors = commands.add_parser("sector").add_subparsers(dest="action", required=True)
    for action in ("initialize", "auth-state", "list", "get", "create", "rename", "delete", "update"):
        sub = sectors.add_parser(action, allow_abbrev=False)
        sub.add_argument("--target", choices=("tdx", "ths"), required=True)
        if action not in ("list", "initialize", "auth-state"):
            selector = sub.add_mutually_exclusive_group(required=True)
            selector.add_argument("--name")
            if action != "create":
                selector.add_argument("--id")
        if action in ("create", "update", "delete", "rename"):
            sub.add_argument("--expected-binding-id")
        if action == "rename":
            sub.add_argument("--new-name", required=True)
        if action == "update":
            sub.add_argument("--mode", choices=("add", "remove", "replace", "clear"), required=True)
            sub.add_argument("--codes", type=lambda value: value.split(","))
            sub.add_argument("--create-if-missing", action="store_true")
    return parser


def run(argv=None) -> int:
    args = build_parser().parse_args(argv)
    try:
        if args.command == "sector":
            options = {key: value for key, value in vars(args).items()
                       if key in {"target", "id", "name", "new_name", "codes", "mode", "create_if_missing", "expected_binding_id"}}
            if args.action == "initialize":
                try:
                    if sys.stdin.isatty():
                        raise ValueError()
                    raw = sys.stdin.read(65537)
                    if len(raw) > 65536:
                        raise ValueError()
                    fields = json.loads(raw)
                    if not isinstance(fields, dict) or None in fields.values() or fields.keys() - {
                        "username", "password", "cookie", "rememberPassword", "path", "prefix", "writable",
                        "mode", "expectedBindingId"
                    }:
                        raise ValueError()
                except ValueError:
                    raise ValueError("Expected a JSON object on stdin without target") from None
                if "rememberPassword" in fields:
                    fields["remember_password"] = fields.pop("rememberPassword")
                if "expectedBindingId" in fields:
                    fields["expected_binding_id"] = fields.pop("expectedBindingId")
                options.update(fields)
            with Client() as client:
                method = {"list": "list_sectors", "auth-state": "get_sector_auth_state"}.get(
                    args.action, args.action + "_sector")
                data = getattr(client, method)(**options)
            if data.get("verified") is False:
                print(json.dumps({"schemaVersion": 1, "ok": False, "command": "sector",
                                  "error": {"code": "sector_partial", "details": data,
                                            "message": "Membership differs from request"}}, ensure_ascii=False),
                      file=sys.stdout if args.json else sys.stderr)
                return 4
        elif args.command == "ensure-agent":
            data = {"agentVersion": ensure_agent()}
        else:
            with Client(license_accepted=True) as client:
                state = client.get_state()
                if args.command == "doctor":
                    data = {
                        "packageVersion": __version__,
                        "runtime": {
                            "initialized": state.initialized,
                            "supported": state.supported,
                            "runtimeHealth": state.runtime_health,
                        },
                        "endpoints": {"tdx": asdict(state.tdx), "ths": asdict(state.ths)},
                    }
                elif args.command == "state":
                    data = asdict(state)
                else:
                    if len(args.code) != 6 or not args.code.isascii() or not args.code.isdigit():
                        raise ValueError("code must be six ASCII digits")
                    targets = ("tdx", "ths") if args.target == "both" else (args.target,)
                    unavailable = [target for target in targets if not getattr(state, target).available]
                    if unavailable:
                        raise RuntimeError(f"target unavailable: {', '.join(unavailable)}")
                    commands = {target: asdict(client.set_code(target, args.code)) for target in targets}
                    if any(not command["accepted"] for command in commands.values()):
                        raise RuntimeError("One or more targets rejected the command")
                    data = {"code": args.code, "targets": list(targets), "commands": commands}
        envelope = {"schemaVersion": 1, "ok": True, "command": args.command, "data": data}
        print(json.dumps(envelope, ensure_ascii=False) if args.json else json.dumps(envelope, ensure_ascii=False, indent=2))
        return 0
    except Exception as error:
        code = "sector_error" if args.command == "sector" else "driver_error"
        if args.command == "sector" and str(error).startswith("ths_") and str(error).isidentifier():
            code = str(error)
        envelope = {
            "schemaVersion": 1,
            "ok": False,
            "command": getattr(args, "command", "unknown"),
            "error": {"code": code, "message": str(error)},
        }
        print(json.dumps(envelope, ensure_ascii=False), file=sys.stdout if args.json else sys.stderr)
        return 6


def entrypoint():
    raise SystemExit(run())
