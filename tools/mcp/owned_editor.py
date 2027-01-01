"""Proof that a receipt still names the editor it was written for (Windows).

The same rules as scripts/AgentEditor.Common.ps1, asked of Windows directly: starting
PowerShell for them cost most of a second on every call.
"""

from contextlib import contextmanager
import ctypes
from ctypes import wintypes
from datetime import datetime, timedelta
import os
import struct

_QUERY_LIMITED_INFORMATION = 0x1000
_SYNCHRONIZE = 0x00100000
_WAIT_TIMEOUT = 0x102
_INSUFFICIENT_BUFFER = 122
_UDP_TABLE_OWNER_PID = 1
# Address family: (row size, port offset, pid offset) of MIB_UDPROW_OWNER_PID / MIB_UDP6ROW_OWNER_PID.
_UDP_ROWS = {2: (12, 4, 8), 23: (28, 20, 24)}

if os.name == 'nt':
    _kernel = ctypes.WinDLL('kernel32', use_last_error=True)
    _kernel.OpenProcess.restype = wintypes.HANDLE
    _kernel.OpenProcess.argtypes = (wintypes.DWORD, wintypes.BOOL, wintypes.DWORD)
    _kernel.CloseHandle.argtypes = (wintypes.HANDLE,)
    _kernel.WaitForSingleObject.argtypes = (wintypes.HANDLE, wintypes.DWORD)
    _kernel.GetProcessTimes.argtypes = (wintypes.HANDLE,) + (ctypes.POINTER(wintypes.FILETIME),) * 4
    _kernel.QueryFullProcessImageNameW.argtypes = (wintypes.HANDLE, wintypes.DWORD, wintypes.LPWSTR, ctypes.POINTER(wintypes.DWORD))
    _udp_table = ctypes.WinDLL('iphlpapi').GetExtendedUdpTable
    _udp_table.argtypes = (ctypes.c_void_p, ctypes.POINTER(wintypes.DWORD), wintypes.BOOL, wintypes.ULONG, ctypes.c_int, wintypes.ULONG)


def _same_path(a: str, b: str) -> bool:
    return os.path.normcase(os.path.abspath(a)) == os.path.normcase(os.path.abspath(b))


def _start_time(handle) -> str:
    """To the 100 ns Windows keeps, spelt as .NET's "o" format does in the receipt."""
    created, *others = (wintypes.FILETIME() for _ in range(4))
    if not _kernel.GetProcessTimes(handle, created, *others):
        raise ctypes.WinError(ctypes.get_last_error())
    seconds, ticks = divmod((created.dwHighDateTime << 32) | created.dwLowDateTime, 10_000_000)
    return f'{(datetime(1601, 1, 1) + timedelta(seconds=seconds)).isoformat()}.{ticks:07}Z'


def _executable(handle) -> str:
    size = wintypes.DWORD(32768)
    path = ctypes.create_unicode_buffer(size.value)
    if not _kernel.QueryFullProcessImageNameW(handle, 0, path, size):
        raise ctypes.WinError(ctypes.get_last_error())
    return path.value


def _port_owners(port: int) -> set[int]:
    owners = set()
    for family, (row, port_at, pid_at) in _UDP_ROWS.items():
        size = wintypes.DWORD(0)
        table = None
        while (code := _udp_table(table, size, False, family, _UDP_TABLE_OWNER_PID, 0)) == _INSUFFICIENT_BUFFER:
            table = ctypes.create_string_buffer(size.value)
        if code:
            raise ctypes.WinError(code)
        for start in range(4, 4 + struct.unpack_from('<I', table)[0] * row, row):
            if struct.unpack_from('>H', table, start + port_at)[0] == port:
                owners.add(struct.unpack_from('<I', table, start + pid_at)[0])
    return owners


@contextmanager
def held_process(receipt: dict):
    """Verify the receipt's process and keep hold of it, so its PID cannot be reused
    until the caller is done. Yields a check to make right before each send."""
    if os.name != 'nt':
        raise RuntimeError('Owned editors are supported on Windows only.')
    pid = int(receipt['pid'])
    handle = _kernel.OpenProcess(_QUERY_LIMITED_INFORMATION | _SYNCHRONIZE, False, pid)
    if not handle:
        raise RuntimeError('The owned editor has exited.')
    try:
        def check_running() -> None:
            if _kernel.WaitForSingleObject(handle, 0) != _WAIT_TIMEOUT:
                raise RuntimeError('The owned editor has exited.')

        def check() -> None:
            check_running()
            if _port_owners(int(receipt['port'])) != {pid}:
                raise RuntimeError('The control port does not belong exclusively to the owned editor.')

        check_running()
        if _start_time(handle) != receipt['startTime']:
            raise RuntimeError('The PID has been reused; refusing to touch this process.')
        if not _same_path(_executable(handle), receipt['executable']):
            raise RuntimeError('The executable no longer matches the ownership receipt.')
        yield check
    finally:
        _kernel.CloseHandle(handle)


def check_identity(receipt: dict, info: dict) -> None:
    """Refuse an endpoint that does not describe itself as the launch the receipt records."""
    background = bool(receipt['background'])
    if bool(info.get('background')) != background or (background and info.get('windowVisible')):
        raise RuntimeError('The endpoint background/visibility policy no longer matches the owned launch.')
    if (info.get('pid') != receipt['pid'] or not _same_path(str(info.get('projectRoot')), receipt['project'])
            or info.get('agentName') != receipt['name'] or not info.get('agentSession') or info.get('autosaveEnabled') is not False):
        raise RuntimeError('The endpoint identity or autosave policy does not match the owned launch.')
