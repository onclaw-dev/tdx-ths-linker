"""Inspect sector authentication without starting desktop linkage."""
from tdx_ths_linker import Client


def main() -> None:
    with Client() as client:
        for target in ("tdx", "ths"):
            state = client.get_sector_auth_state(target)
            print(target, state.get("status", state["authenticated"]), state.get("prefix"), state.get("writable"))
            if target == "ths" and state.get("passwordSaved") is True:
                print("Login credentials are saved locally.")
                # Only after explicit confirmation, forget the saved password:
                # client.initialize_sector("ths", mode="update", remember_password=False,
                #                          expected_binding_id=state["bindingId"])
            if state["authenticated"]:
                groups = client.list_sectors(target)
                print("Groups in scope", len(groups["sectors"]))


if __name__ == "__main__":
    main()
