"""Inspect sector authentication without starting desktop linkage."""
from tdx_ths_linker import Client


def main() -> None:
    with Client() as client:
        for target in ("tdx", "ths"):
            state = client.get_sector_auth_state(target)
            print(target, state["authenticated"])
            if state["authenticated"]:
                groups = client.list_sectors(target)
                print("Groups in scope", len(groups["sectors"]))


if __name__ == "__main__":
    main()
