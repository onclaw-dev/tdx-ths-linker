"""Use the Web installation directly with Python requests."""

import argparse
import secrets
import time
import webbrowser

import requests

parser = argparse.ArgumentParser()
parser.add_argument("--accept-license", action="store_true", help=argparse.SUPPRESS)
parser.add_argument("--target", choices=("tdx", "ths"))
parser.add_argument("--code")
args = parser.parse_args()
if bool(args.code) != bool(args.target):
    parser.error("--code and --target must be supplied together")

base = "http://127.0.0.1:17654/v1"
activation_url = "onclaw-tdx-ths://activate?v=1"
webbrowser.open(activation_url)
deadline = time.monotonic() + 10
while time.monotonic() < deadline:
    try:
        health = requests.get(f"{base}/health", timeout=1)
        health.raise_for_status()
        if health.json().get("writeAuthorized"):
            break
    except requests.RequestException:
        pass
    time.sleep(0.25)
else:
    raise SystemExit("Agent did not start within 10 seconds")

response = requests.post(
    f"{base}/initialize", json={"licenseAccepted": True}, timeout=2
)
response.raise_for_status()
state = requests.get(f"{base}/state", timeout=2)
state.raise_for_status()
print(state.json())

if args.code:
    command = requests.post(
        f"{base}/set-code",
        json={
            "target": args.target,
            "code": args.code,
            "clientId": "python-http-example",
            "requestId": secrets.token_hex(16),
        },
        timeout=2,
    )
    command.raise_for_status()
    print(command.json())
