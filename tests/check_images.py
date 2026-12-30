"""Check STM32F105RCT6 ELF and binary layout without connecting a board.

Run after both builds. This checks the signed container format and payload.
Signature acceptance and startup on the target require bench validation.
"""
import argparse
from pathlib import Path
import struct
import subprocess


ROOT = Path(__file__).resolve().parents[1]
FLASH = 0x08000000
APP = 0x08004000
CONFIG = 0x0803F000
CONFIG_END = 0x08040000
SIGNATURE_SIZE = 128
VERSION_RECORD = struct.pack("<4sI", b"VERS", 2)


def require(condition, message):
    if not condition:
        raise ValueError(message)


def check_binary(path, base, limit):
    data = path.with_suffix(".bin").read_bytes()
    lines = subprocess.check_output(
        ["arm-none-eabi-nm", "--defined-only", str(path.with_suffix(".elf"))],
        text=True,
    ).splitlines()
    symbols = {}
    for line in lines:
        address, _, name = line.split(maxsplit=2)
        symbols[name] = int(address, 16)

    require(8 <= len(data) <= limit - base, f"{path} size outside flash region")
    require(symbols["g_pfnVectors"] == base, f"{path} vector table misplaced")
    require(symbols["_app_start"] == APP, f"{path} application address mismatch")
    require(symbols["_config_start"] == CONFIG and symbols["_config_end"] == CONFIG_END,
            f"{path} configuration reservation must cover the final two flash pages")
    stack, reset = struct.unpack_from("<II", data)
    require(stack == symbols["_estack"] == 0x2000FFF0, f"{path} initial stack mismatch")
    require(reset == (symbols["Reset_Handler"] | 1) and base < reset < base + len(data),
            f"{path} invalid reset vector")
    return data, symbols


def check_build(folder, watchdog):
    boot, _ = check_binary(folder / "BootStub", FLASH, APP)
    raw, symbols = check_binary(folder / "CanFilter", APP, CONFIG)
    signed = (folder / "CanFilter.bin.signed").read_bytes()
    for name in ("HAL_IWDG_Init", "HAL_IWDG_Refresh"):
        require((name in symbols) == watchdog, f"{folder} unexpected linkage for {name}")
    require(len(signed) == len(raw) + len(VERSION_RECORD) + SIGNATURE_SIZE,
            "Wrong signing trailer size")
    require(len(signed) < 32768 and len(signed) % 4 == 0,
            "Signed application exceeds the CAN loader's word-aligned size range")
    for kib in (64, 128, 256):
        require(APP + len(signed) <= FLASH + kib * 1024 - (CONFIG_END - CONFIG),
                f"Signed application overlaps the configuration area on {kib} KiB flash")
    require(symbols["_image_end"] == APP + len(signed) <= CONFIG,
            "Signed application end disagrees with linker or overlaps configuration")
    require(struct.unpack_from("<I", signed)[0] == len(signed) - SIGNATURE_SIZE,
            "Signed length header mismatch")
    require(signed[4:-SIGNATURE_SIZE] == raw[4:] + VERSION_RECORD,
            "Stale application payload or wrong version record")
    print(f"{folder} OK  BootStub {len(boot)} bytes  signed app {len(signed)} bytes  "
          f"first free address 0x{symbols['_image_end']:08X}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("release", type=Path, nargs="?", default=ROOT / "board/build")
    parser.add_argument("debug", type=Path, nargs="?", default=ROOT / "board/build/debug")
    args = parser.parse_args()
    check_build(args.release, watchdog=True)
    check_build(args.debug, watchdog=False)
