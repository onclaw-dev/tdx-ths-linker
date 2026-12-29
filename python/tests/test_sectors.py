import json
from tdx_ths_linker import Client, cli


class Transport:
    def __init__(self):
        self.calls = []

    def request(self, path, method, body):
        self.calls.append((path, method, body))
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
