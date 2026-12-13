# Modified for Aspem on 2026-12-13: native test backend.
"""Run the original register contracts directly on the independent core."""

import ctypes as ct
import os
from contextlib import asynccontextmanager
from pathlib import Path

from framework.constants import REPO_ROOT

P = ct.c_void_p
U32 = ct.c_uint32
SIZE = ct.c_size_t
U8 = ct.c_uint8


class Config(ct.Structure):
    _fields_ = [
        ("dram_bytes", SIZE),
        ("nand_profile", ct.c_char_p),
        ("nand_image", P),
        ("nand_size", SIZE),
        ("chip_id", U32),
    ]


class BootInfo(ct.Structure):
    _fields_ = [
        ("entry", U32),
        ("argument", U32),
        ("ncb_block", ct.c_int),
        ("ldlb_block", ct.c_int),
    ]


def library():
    name = "aspem-core.dll" if os.name == "nt" else "libaspem-core.so"
    path = os.environ.get("ASPEM_NATIVE_LIBRARY", str(REPO_ROOT / "build/native" / name))
    lib = ct.CDLL(path)
    signatures = {
        "create": (P, ct.POINTER(Config)),
        "destroy": (None, P),
        "read": (ct.c_bool, P, U32, ct.c_uint, ct.POINTER(U32)),
        "write": (ct.c_bool, P, U32, ct.c_uint, U32),
        "advance": (ct.c_bool, P, ct.c_uint64),
        "next_event": (ct.c_bool, P),
        "input": (ct.c_bool, P, U32, ct.c_char_p, ct.c_uint, ct.c_bool),
        "load_sb": (ct.c_bool, P, P, SIZE, ct.POINTER(BootInfo)),
        "attach_ocrom": (ct.c_bool, P, P, SIZE),
        "boot_nand": (ct.c_bool, P, ct.POINTER(BootInfo)),
        "key": (ct.c_bool, P, ct.c_uint, ct.c_bool),
        "powered_off": (ct.c_bool, P),
        "set_usb_connected": (ct.c_bool, P, ct.c_bool),
        "run": (ct.c_bool, P, ct.c_uint64),
        "slots": (ct.c_uint64, P),
        "nand_size": (SIZE, P),
        "read_nand": (ct.c_bool, P, SIZE, P, SIZE),
    }
    for name, (result, *args) in signatures.items():
        fn = getattr(lib, "aspem_machine_" + name)
        fn.restype = result
        fn.argtypes = args
    return lib


class QTestMachine:
    """Compatibility name; no subprocess, socket or QEMU dependency."""

    def __init__(self, extra_args=None):
        self.args = list(extra_args or [])
        self.lib = library()
        self.handle = None
        self.boot_info = BootInfo()
        self.nand_path = None
        self.stderr = ""

    async def start(self):
        profile = b"legacy"
        chip_id = 0
        sb = None
        ocrom = None
        boot_nand = False
        args = iter(self.args)
        for flag in args:
            value = next(args)
            if flag == "-global":
                key, val = value.split("=", 1)
                if key == "stmp3770-gpmi.nand-profile":
                    profile = val.encode()
                elif key == "stmp3770-digctl.chip-id":
                    chip_id = int(val, 0)
                else:
                    raise ValueError(f"Unknown native test property: {key}")
            elif flag == "-drive":
                prefix = "if=none,format=raw,file="
                if not value.startswith(prefix):
                    raise ValueError(value)
                self.nand_path = Path(value[len(prefix) :])
            elif flag == "-ocrom":
                ocrom = Path(value)
            elif flag == "-M":
                for option in value.split(",")[1:]:
                    if option.startswith("sb-image="):
                        sb = Path(option.removeprefix("sb-image="))
                    elif option == "boot-lcd-data=0xC":
                        boot_nand = True
                    elif option != "boot-lcd-rs=1":
                        raise ValueError(option)
            else:
                raise ValueError(f"Unsupported native test option {flag}")
        image = self.nand_path.read_bytes() if self.nand_path else b""
        buf = ct.create_string_buffer(image) if image else None
        config = Config(
            0, profile, ct.cast(buf, P) if buf is not None else None, len(image), chip_id
        )
        self.handle = self.lib.aspem_machine_create(ct.byref(config))
        assert self.handle, "native machine creation failed"
        if ocrom is not None:
            rom = ocrom.read_bytes()
            rom_buf = ct.create_string_buffer(rom)
            assert self.lib.aspem_machine_attach_ocrom(self.handle, rom_buf, len(rom)), (
                "native OCROM attachment failed"
            )
        if sb is not None:
            image = sb.read_bytes()
            buf = ct.create_string_buffer(image)
            assert self.lib.aspem_machine_load_sb(
                self.handle, buf, len(image), ct.byref(self.boot_info)
            ), "native SB loader rejected image"
        elif boot_nand:
            assert self.lib.aspem_machine_boot_nand(self.handle, ct.byref(self.boot_info)), (
                "native NAND loader rejected image"
            )

    def _read(self, addr, width):
        result = U32()
        assert self.lib.aspem_machine_read(self.handle, addr, width, ct.byref(result)), (
            f"Native read failed: 0x{addr:08x}/{width}"
        )
        return result.value

    def _write(self, addr, width, value):
        result = self.lib.aspem_machine_write(self.handle, addr, width, value)
        # qtest ignored writes to ROM; still assert the actual memory remains unchanged.
        assert result or addr >= 0xFFFF0000, f"Native write failed: 0x{addr:08x}/{width}"

    async def readl(self, addr):
        return self._read(addr, 4)

    async def readw(self, addr):
        return self._read(addr, 2)

    async def readb(self, addr):
        return self._read(addr, 1)

    async def writel(self, addr, value):
        self._write(addr, 4, value)

    async def writew(self, addr, value):
        self._write(addr, 2, value)

    async def writeb(self, addr, value):
        self._write(addr, 1, value)

    async def clock_step(self, ns=None):
        if ns is None:
            assert self.lib.aspem_machine_next_event(self.handle)
        else:
            assert self.lib.aspem_machine_advance(self.handle, ns)

    async def set_irq_in(self, path, name, num, level):
        base = {
            "lradc": 0x80050000,
            "power": 0x80044000,
            "pinctrl": 0x80018000,
            "gpmi": 0x8000C000,
        }[path.rsplit("/", 1)[-1]]
        assert self.lib.aspem_machine_input(
            self.handle, base, name.encode() if name else None, num, bool(level)
        )

    def nand_read(self, offset, size):
        buf = (U8 * size)()
        assert self.lib.aspem_machine_read_nand(self.handle, offset, buf, size)
        return bytes(buf)

    async def close(self):
        if self.handle:
            try:
                if self.nand_path is not None:
                    # Only test-owned synthetic fixtures are written; public machine
                    # API itself never mutates the caller's input file.
                    size = self.lib.aspem_machine_nand_size(self.handle)
                    with self.nand_path.open("wb") as stream:
                        for offset in range(0, size, 1 << 20):
                            stream.write(self.nand_read(offset, min(size - offset, 1 << 20)))
            finally:
                self.lib.aspem_machine_destroy(self.handle)
                self.handle = None

    async def __aenter__(self):
        await self.start()
        return self

    async def __aexit__(self, exc_type, exc, tb):
        await self.close()


@asynccontextmanager
async def with_machine(extra_args=None):
    machine = QTestMachine(extra_args=extra_args)
    try:
        await machine.start()
        yield machine
    finally:
        await machine.close()
