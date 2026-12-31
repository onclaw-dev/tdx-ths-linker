import json
import uuid
from typing import Any, Dict, Optional, Sequence, Literal
from urllib.error import HTTPError, URLError
from urllib.request import Request, urlopen

from .bootstrap import ensure_agent
from .contracts import CommandResult, EndpointState, InitResult, RuntimeState, Target
from .exceptions import AgentConnectionError, ClientClosedError


def _validate_set_code(target: str, code: str) -> None:
    if isinstance(code, str) and len(code) == 6 and code.isascii():
        if code.isdigit() or code in {"1A0001", "1B0688"}:
            return
        if target == "ths" and code.startswith(("1A", "1B")) and code[2:].isdigit():
            return
    raise ValueError("Use six ASCII digits, 1A0001 or 1B0688. THS also accepts 1A/1B plus four digits.")


class HttpTransport:
    def __init__(self, base_url: str = "http://127.0.0.1:17654") -> None:
        self.base_url = base_url.rstrip("/")

    def request(self, path: str, method: str = "GET", body: Optional[Dict[str, Any]] = None):
        data = None if body is None else json.dumps(body).encode("utf-8")
        request = Request(
            f"{self.base_url}{path}",
            data=data,
            method=method,
            headers={"Accept": "application/json", "Content-Type": "application/json"},
        )
        try:
            with urlopen(request, timeout=120.0 if path == "/v1/sector" else 5.0) as response:
                return json.loads(response.read().decode("utf-8"))
        except HTTPError as error:
            detail = error.read().decode("utf-8", errors="replace")
            if path == "/v1/sector":
                try:
                    message = json.loads(detail)["error"]
                except (ValueError, KeyError, TypeError):
                    message = f"agent_http_{error.code}"
                raise AgentConnectionError(message) from error
            raise AgentConnectionError(f"Agent HTTP {error.code}: {detail}") from error
        except URLError as error:
            raise AgentConnectionError(f"Agent unavailable: {error.reason}") from error


def _endpoint(value: Dict[str, Any]) -> EndpointState:
    return EndpointState(
        name=value.get("name", ""),
        code=value.get("code", ""),
        health=value.get("health", "unavailable"),
        last_error=value.get("lastError", ""),
        updated_at=int(value.get("updatedAt", 0)),
        last_scan_at=int(value.get("lastScanAt", 0)),
        last_resolved_offset=int(value.get("lastResolvedOffset", 0)),
        available=bool(value.get("available", False)),
        using_fallback=bool(value.get("usingFallback", False)),
        direct_read=bool(value.get("directRead", False)),
        pid=int(value.get("pid", 0)),
    )


class Client:
    def __init__(
        self,
        license_accepted: Optional[bool] = None,
        *,
        base_url: str = "http://127.0.0.1:17654",
        client_id: Optional[str] = None,
        _transport=None,
        _ensure=True,
    ) -> None:
        if _transport is None and _ensure:
            ensure_agent(base_url=base_url)
        self._transport = _transport or HttpTransport(base_url)
        self._client_id = client_id or f"python-{uuid.uuid4().hex}"
        self._sector_bindings: Dict[Target, str] = {}
        self._closed = False
        if license_accepted is not None:
            self.initialize(license_accepted)

    @property
    def closed(self) -> bool:
        return self._closed

    def _require_open(self) -> None:
        if self._closed:
            raise ClientClosedError("Client is closed")

    def initialize(self, license_accepted: bool) -> InitResult:
        self._require_open()
        value = self._transport.request(
            "/v1/initialize", "POST", {"licenseAccepted": bool(license_accepted)}
        )
        return InitResult(
            ok=bool(value.get("ok")),
            license_state=value.get("licenseState", "unaccepted"),
            runtime_health=value.get("runtimeHealth", "unavailable"),
            message=value.get("message", ""),
        )

    def get_state(self) -> RuntimeState:
        self._require_open()
        value = self._transport.request("/v1/state")
        return RuntimeState(
            initialized=bool(value.get("initialized")),
            supported=bool(value.get("isSupported")),
            active=bool(value.get("active")),
            last_activity_at=int(value.get("lastActivityAt", 0)),
            activity_state=value.get("activityState", "cold"),
            state_generation=int(value.get("stateGeneration", 0)),
            stale=bool(value.get("stale", False)),
            refreshed_at=int(value.get("refreshedAt", 0)),
            runtime_health=value.get("runtimeHealth", "unavailable"),
            license_state=value.get("licenseState", "unaccepted"),
            message=value.get("message", ""),
            ths=_endpoint(value.get("ths", {})),
            tdx=_endpoint(value.get("tdx", {})),
        )

    def set_code(self, target: Target, code: str) -> CommandResult:
        self._require_open()
        if target not in {"tdx", "ths"}:
            raise ValueError("target must be 'tdx' or 'ths'")
        _validate_set_code(target, code)
        request_id = f"request-{uuid.uuid4().hex}"
        value = self._transport.request(
            "/v1/set-code",
            "POST",
            {
                "target": target,
                "code": code,
                "clientId": self._client_id,
                "requestId": request_id,
            },
        )
        return CommandResult(
            ok=bool(value.get("ok")),
            accepted=bool(value.get("accepted")),
            status=value.get("status", ""),
            target=value.get("target", target),
            code=value.get("code", code),
            client_id=value.get("clientId", self._client_id),
            request_id=value.get("requestId", request_id),
            message=value.get("message", ""),
        )

    def _sector(self, target: Target, action: str, **fields: Any) -> Dict[str, Any]:
        self._require_open()
        body = {k: v for k, v in fields.items() if v is not None}
        read = action in ("list", "get")
        if action in ("create", "update", "delete", "rename") and target in self._sector_bindings:
            body.setdefault("expectedBindingId", self._sector_bindings[target])
        result = self._transport.request("/v1/sector", "POST", {
            "action": action, "target": target, **body,
        })
        if read or action == "initialize":
            if result.get("bindingId"):
                self._sector_bindings[target] = result["bindingId"]
            else:
                self._sector_bindings.pop(target, None)
        return result

    def initialize_sector(
        self, target: Target, *, path: Optional[str] = None,
        mode: Optional[Literal["replace", "restore", "update", "clear"]] = None,
        expected_binding_id: Optional[str] = None,
        username: Optional[str] = None, password: Optional[str] = None,
        remember_password: Optional[bool] = None, cookie: Optional[str] = None,
        prefix: Optional[str] = None, writable: Optional[bool] = None,
    ) -> Dict[str, Any]:
        return self._sector(target, "initialize", path=path, mode=mode, username=username,
                            expectedBindingId=expected_binding_id,
                            password=password, rememberPassword=remember_password,
                            cookie=cookie, prefix=prefix, writable=writable)

    def get_sector_auth_state(self, target: Target) -> Dict[str, Any]:
        return self._sector(target, "authState")

    def list_sectors(self, target: Target) -> Dict[str, Any]:
        return self._sector(target, "list")

    def get_sector(self, target: Target, *, name: Optional[str] = None,
                   id: Optional[str] = None) -> Dict[str, Any]:
        return self._sector(target, "get", name=name, id=id)

    def create_sector(self, target: Target, name: str, *,
                      expected_binding_id: Optional[str] = None) -> Dict[str, Any]:
        return self._sector(target, "create", name=name, expectedBindingId=expected_binding_id)

    def rename_sector(self, target: Target, new_name: str, *, name: Optional[str] = None,
                      id: Optional[str] = None, expected_binding_id: Optional[str] = None) -> Dict[str, Any]:
        return self._sector(target, "rename", name=name, id=id, newName=new_name,
                            expectedBindingId=expected_binding_id)

    def delete_sector(self, target: Target, *, name: Optional[str] = None,
                      id: Optional[str] = None, expected_binding_id: Optional[str] = None) -> Dict[str, Any]:
        return self._sector(target, "delete", name=name, id=id, expectedBindingId=expected_binding_id)

    def update_sector(self, target: Target, *, mode: Literal["add", "remove", "replace", "clear"],
                      name: Optional[str] = None, id: Optional[str] = None,
                      codes: Optional[Sequence[str]] = None,
                      create_if_missing: bool = False,
                      expected_binding_id: Optional[str] = None) -> Dict[str, Any]:
        return self._sector(target, "update", name=name, id=id, mode=mode,
                            codes=codes, createIfMissing=create_if_missing, expectedBindingId=expected_binding_id)

    def close(self) -> None:
        self._closed = True

    def __enter__(self):
        self._require_open()
        return self

    def __exit__(self, exc_type, exc_value, traceback) -> None:
        self.close()
