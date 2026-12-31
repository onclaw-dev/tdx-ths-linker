import json

import pytest

from tdx_ths_linker import Client, cli


class FakeTransport:
    def __init__(self):
        self.calls = []

    def request(self, path, method="GET", body=None):
        self.calls.append((path, method, body))
        if path == "/v1/initialize":
            return {"ok": True, "licenseState": "accepted", "runtimeHealth": "ready", "message": "ready"}
        if path == "/v1/state":
            endpoint = {
                "name": "tdx", "code": "600000", "health": "ready", "lastError": "",
                "updatedAt": 1, "lastScanAt": 1, "lastResolvedOffset": 0, "available": True,
                "usingFallback": False, "directRead": True, "pid": 1,
            }
            return {
                "initialized": True, "isSupported": True, "active": True,
                "lastActivityAt": 1, "runtimeHealth": "ready", "licenseState": "accepted",
                "message": "ready", "tdx": endpoint, "ths": {**endpoint, "name": "ths"},
                "activityState": "hot", "stateGeneration": 1, "stale": False,
                "refreshedAt": 1,
            }
        return {**body, "ok": True, "accepted": True, "status": "accepted", "message": "accepted"}


def test_python_client_uses_agent_http_contract():
    transport = FakeTransport()
    client = Client(_transport=transport, _ensure=False, client_id="python-test")
    assert client.initialize(True).ok
    assert client.get_state().tdx.code == "600000"
    command = client.set_code("tdx", "600825")
    assert command.accepted
    assert transport.calls[-1][2]["clientId"] == "python-test"
    assert transport.calls[-1][2]["requestId"].startswith("request-")


@pytest.mark.parametrize("target,code,valid", [
    ("ths", "1A0001", True), ("ths", "1B0688", True),
    ("tdx", "1A0001", True), ("both", "1B0688", True),
    ("ths", "1B0008", True), ("tdx", "1B0008", False), ("both", "1B0008", False),
    ("ths", "1C0001", False), ("ths", "1A000X", False),
])
def test_index_targets(monkeypatch, target, code, valid):
    transport = FakeTransport()
    monkeypatch.setattr(cli, "Client", lambda **kw: Client(_transport=transport, _ensure=False, **kw))
    assert cli.run(["--json", "set", code, "--target", target]) == (0 if valid else 6)
    writes = [(body["target"], body["code"]) for path, _, body in transport.calls if path == "/v1/set-code"]
    targets = ["tdx", "ths"] if target == "both" else [target]
    assert writes == ([(name, code) for name in targets] if valid else [])
    if not valid and target != "both":
        with pytest.raises(ValueError):
            Client(_transport=transport, _ensure=False).set_code(target, code)


def test_close_is_idempotent_without_owning_runtime():
    client = Client(_transport=FakeTransport(), _ensure=False)
    client.close()
    client.close()
    assert client.closed


def test_cli_returns_both_submissions_without_readback(monkeypatch, capsys):
    transport = FakeTransport()
    client = Client(_transport=transport, _ensure=False, client_id="python-test")
    monkeypatch.setattr(cli, "Client", lambda **kwargs: client)
    assert cli.run(["--json", "set", "600825", "--target", "both"]) == 0
    data = json.loads(capsys.readouterr().out)["data"]
    assert set(data) == {"code", "targets", "commands"}
    assert data["commands"]["ths"]["accepted"]
    assert [path for path, _, _ in transport.calls] == [
        "/v1/state", "/v1/set-code", "/v1/set-code"
    ]
    assert not hasattr(client, "set_code_and_wait")
    assert not hasattr(client, "get_command_status")


@pytest.mark.parametrize("flag", ["--wait", "--timeout", "--poll-interval"])
def test_cli_rejects_obsolete_options(flag):
    with pytest.raises(SystemExit) as error:
        cli.build_parser().parse_args(["set", "600825", "--target", "tdx", flag])
    assert error.value.code == 2


@pytest.mark.parametrize("flags", [[], ["--accept-license"]])
def test_cli_state_initializes_without_a_required_flag(monkeypatch, capsys, flags):
    transport = FakeTransport()
    monkeypatch.setattr(cli, "Client", lambda **kw: Client(_transport=transport, _ensure=False, **kw))
    assert cli.run(["--json", *flags, "state"]) == 0
    assert json.loads(capsys.readouterr().out)["data"]["tdx"]["code"] == "600000"
    assert transport.calls[0] == ("/v1/initialize", "POST", {"licenseAccepted": True})
    assert "--accept-license" not in cli.build_parser().format_help()
