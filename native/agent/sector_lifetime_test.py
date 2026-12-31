"""Exercise WinRT across real HTTP worker lifetimes in one Agent process."""

import ctypes
import http.client
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import time


def request(body: str = "") -> dict:
    # The socket can close just before the worker future becomes ready.
    for _ in range(20):
        conn = http.client.HTTPConnection("127.0.0.1", 17655, timeout=3)
        try:
            if body:
                conn.request("POST", "/v1/sector", body, {"Content-Type": "application/json"})
            else:
                conn.request("GET", "/v1/health")
            response = conn.getresponse()
            data = json.loads(response.read())
            if response.status != (400 if "error" in data else 200):
                raise AssertionError((response.status, data))
            if data.get("error") != "sector_busy":
                return data
        finally:
            conn.close()
        time.sleep(0.01)
    raise AssertionError("sector worker remained busy")


def run(agent: str, home: Path) -> None:
    (home / "T0002" / "blocknew").mkdir(parents=True)
    user32 = ctypes.windll.user32
    user32.FindWindowW.restype = ctypes.c_void_p
    window_class = "OnclawSectorFixtureWindow"
    if user32.FindWindowW(window_class, None):
        sys.exit(77)

    with subprocess.Popen([agent]) as child:
        try:
            for _ in range(100):
                if child.poll() is not None:
                    raise AssertionError(f"Agent startup failed: {child.returncode}")
                window = ctypes.c_void_p(user32.FindWindowW(window_class, None))
                owner = ctypes.c_ulong()
                if window and user32.GetWindowThreadProcessId(window, ctypes.byref(owner)):
                    if owner.value != child.pid:
                        sys.exit(77)
                    try:
                        if request()["ok"]:
                            break
                    except ConnectionRefusedError:
                        pass
                time.sleep(0.05)
            else:
                raise AssertionError("Agent did not start")

            for target in ("tdx", "ths"):
                summary = request(json.dumps(dict(action="authState", target=target)))
                assert summary["target"] == target and not summary["authenticated"]
                assert not summary["writable"] and summary["prefix"] == "LK"
                assert not {"account", "path", "password", "cookie"}.intersection(summary)
            init = dict(action="initialize", target="tdx", path=str(home))
            first = request(json.dumps(init))
            assert first == dict(target="tdx", authenticated=True, configured=True, status="ready",
                                 prefix="LK", writable=False, explicitDirectory=True, bindingId=first["bindingId"])
            assert request('{"target":"tdx","action":"authState"}')["authenticated"]
            denied = request('{"action":"create","target":"tdx","name":"LKtest"}')
            if denied != {"error": "sector_read_only"}:
                raise AssertionError("Default scope unexpectedly allowed writes")
            for _ in range(100):
                result = request('{"target":"tdx","action":"list"}')
                if result.get("sectors") != [] or result.get("verificationScope") != "disk":
                    raise AssertionError(result)
                result = request('{"target":"ths","action":"list"}')
                if result != {"error": "ths_login_required"}:
                    raise AssertionError(result)
            if request("{") != {"error": "invalid_sector_request"}:
                raise AssertionError("malformed JSON was not rejected")
            if request('{"target":"tdx","action":"list"}')["sectors"] or not request()["ok"]:
                raise AssertionError("Agent did not recover")

            # Each request reopens the persisted settings. A custom scope must
            # govern selection by ID as well as by name.
            def tdx(action, **fields):
                return request(json.dumps(dict(target="tdx", action=action, **fields)))

            configured = tdx("initialize", mode="replace", path=str(home), prefix="QA", writable=True)
            assert configured["authenticated"] and configured == tdx("initialize", mode="restore")
            assert tdx("authState") == dict(target="tdx", authenticated=True, prefix="QA",
                                           writable=True, explicitDirectory=True, configured=True,
                                           status="ready", bindingId=configured["bindingId"])
            assert request(json.dumps(dict(action="initialize", mode="update", target="ths", rememberPassword=False,
                                           expectedBindingId="stale")))["error"] == "ths_binding_changed"
            created = tdx("create", name="QA1")
            assert created["verified"]
            assert tdx("create", name="LK1") == {"error": "invalid_sector_request"}
            assert [g["name"] for g in tdx("list")["sectors"]] == ["QA1"]
            assert tdx("initialize", path=str(home), prefix="QA", writable=False)["authenticated"]
            assert tdx("get", id=created["id"])["name"] == "QA1"
            assert tdx("delete", id=created["id"]) == {"error": "sector_read_only"}
            assert tdx("initialize", path=str(home), writable=True)["authenticated"]
            assert tdx("list")["sectors"] == []
            assert tdx("delete", id=created["id"]) == {"error": "sector_not_found"}
            assert tdx("create", name="LK1")["verified"]
            assert request(json.dumps(init))["authenticated"]
            assert tdx("create", name="LK2") == {"error": "sector_read_only"}

            init["path"] = ""
            assert not request(json.dumps(init))["authenticated"]
            assert not request('{"target":"tdx","action":"authState"}')["authenticated"]
            if child.poll() is not None or not user32.PostMessageW(window, 0x0010, 0, 0):
                raise AssertionError("could not close test Agent")
            if child.wait(timeout=5) != 0:
                raise AssertionError(f"Agent exit: {child.returncode:#x}")
        finally:
            if child.poll() is None:
                child.kill()


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as directory:
        run(sys.argv[1], Path(directory))
