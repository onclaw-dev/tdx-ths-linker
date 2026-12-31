import io
import json
from tdx_ths_linker import Client, cli


def test_ths_binding():
    class Managed:
        def request(self, path, method="GET", body=None):
            calls.append(body.get("expectedBindingId"))
            return {"bindingId": "current"} if body["action"] == "list" else {}

    calls = []
    with Client(_transport=Managed()) as client:
        client.create_sector("ths", "AI1")
        client.list_sectors("ths")
        client.create_sector("ths", "AI2")
        client.delete_sector("ths", id="1", expected_binding_id="original")
        client.delete_sector("tdx", id="1")
    assert calls == [None, None, "current", "original", None]


def test_scope_and_first_write():
    class Scoped(Transport):
        def request(self, path, method, body):
            result = super().request(path, method, body)
            if body["action"] == "initialize" and body["target"] == "ths":
                result["bindingId"] = "cookie-session" if "cookie" in body else "password-session"
            return result

    transport = Scoped()
    with Client(_transport=transport) as client:
        for target, config in [
            ("ths", dict(username="fixture", password="example", remember_password=True)),
            ("tdx", dict(path=r"D:\new_tdx")),
            ("ths", dict(cookie="userid=123")),
        ]:
            result = client.initialize_sector(target, prefix="QA", writable=True, **config)
            client.create_sector(target, "QA1")
            init, write = [call[2] for call in transport.calls[-2:]]
            assert init["prefix"] == "QA" and init["writable"] is True
            assert write["action"] == "create"
            assert write.get("expectedBindingId") == result.get("bindingId")
            if target == "ths":
                assert result["bindingId"]


def test_sector_authentication(monkeypatch, capsys):
    transport = Transport()
    with Client(_transport=transport) as client:
        client.initialize_sector("tdx", path="")
        client.initialize_sector("ths", username="fixture", password="example", remember_password=False)
        client.initialize_sector("ths", cookie="userid=123")
        client.get_sector_auth_state("tdx")
    monkeypatch.setattr(cli, "Client", lambda: Client(_transport=transport))
    monkeypatch.setattr(cli.sys, "stdin", io.StringIO('{"cookie":"userid=123"}'))
    for action in ("initialize", "auth-state"):
        assert cli.run(["--json", "sector", action, "--target", "ths"]) == 0
        assert "userid" not in capsys.readouterr().out
    assert all(call[:2] == ("/v1/sector", "POST") for call in transport.calls)
    assert [call[2] for call in transport.calls] == [
        dict(target="tdx", action="initialize", path=""),
        dict(target="ths", action="initialize", username="fixture", password="example", rememberPassword=False),
        dict(target="ths", action="initialize", cookie="userid=123"),
        dict(target="tdx", action="authState"),
        dict(target="ths", action="initialize", cookie="userid=123"),
        dict(target="ths", action="authState"),
    ]


class Transport:
    def __init__(self):
        self.calls = []

    def request(self, path, method, body):
        self.calls.append((path, method, body))
        if body["action"] in ("initialize", "authState"):
            return {"target": body["target"], "authenticated": True}
        return {"verified": False, "failed": ["000001"]}


def test_sector_protocol():
    transport = Transport()
    with Client(_transport=transport) as client:
        client.update_sector("ths", name="AI观察", mode="replace",
                             codes=["000001", "600000"], create_if_missing=True)
        client.list_sectors("tdx")
        client.get_sector("tdx", id="AI1000")
        client.create_sector("tdx", "AI观察")
        client.rename_sector("tdx", "AI测试", name="AI观察")
        client.delete_sector("tdx", name="AI测试")
    assert transport.calls[0] == ("/v1/sector", "POST", {
        "action": "update", "target": "ths", "name": "AI观察", "mode": "replace",
        "codes": ["000001", "600000"], "createIfMissing": True,
    })
    assert [body["action"] for _, _, body in transport.calls] == [
        "update", "list", "get", "create", "rename", "delete",
    ]


def test_file_verification(monkeypatch, capsys):
    payload = {"verified": True, "created": True, "verificationScope": "disk",
               "warning": "tdx_catalog_reload_unverified"}
    transport = Transport()
    transport.request = lambda *args: payload
    monkeypatch.setattr(cli, "Client", lambda **kwargs: Client(_transport=transport))
    assert cli.run(["--json", "sector", "create", "--target", "tdx", "--name", "AI观察"]) == 0
    assert json.loads(capsys.readouterr().out)["data"] == payload


def test_sector_partial(monkeypatch, capsys):
    transport = Transport()
    monkeypatch.setattr(cli, "Client", lambda **kwargs: Client(_transport=transport))
    assert cli.run(["--json", "sector", "update", "--target", "ths", "--mode", "add",
                    "--name", "AI观察", "--codes", "000001,600000"]) == 4
    assert json.loads(capsys.readouterr().out)["error"]["details"]["failed"] == ["000001"]


def test_forget_password(monkeypatch, capsys):
    def forget(path, method, body):
        assert body == {"action": "initialize", "mode": "update", "rememberPassword": False,
                        "target": "ths", "expectedBindingId": "reviewed"}
        return {"target": "ths", "passwordSaved": False}

    transport = Transport()
    transport.request = forget
    monkeypatch.setattr(cli, "Client", lambda **kwargs: Client(_transport=transport))
    monkeypatch.setattr(cli.sys, "stdin", io.StringIO(
        '{"mode":"update","rememberPassword":false,"expectedBindingId":"reviewed"}'))
    assert cli.run(["--json", "sector", "initialize", "--target", "ths"]) == 0
    assert json.loads(capsys.readouterr().out)["data"]["passwordSaved"] is False


def test_restore_and_clear_bindings():
    calls = []

    class Sessions:
        def request(self, path, method, body):
            calls.append(body)
            if body.get("mode") == "clear":
                return {"status": "unconfigured"}
            return {"bindingId": "other" if body["action"] == "authState" else body["target"]}

    with Client(_transport=Sessions()) as client:
        for target in ("tdx", "ths"):
            client.initialize_sector(target, mode="restore")
        client.get_sector_auth_state("tdx")
        client.rename_sector("tdx", "LK1", id="1")
        client.delete_sector("tdx", id="1", expected_binding_id="original")
        client.initialize_sector("tdx", mode="clear", expected_binding_id="tdx")
        client.create_sector("tdx", "LK1")
        client.create_sector("ths", "LK1")
    assert calls[0] == {"action": "initialize", "target": "tdx", "mode": "restore"}
    assert [c.get("expectedBindingId") for c in calls[3:]] == ["tdx", "original", "tdx", None, "ths"]
