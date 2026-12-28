from __future__ import annotations

import contextlib
import io
import struct
import types
import unittest
from unittest import mock

from fujinet_tools import file as file_cli
from fujinet_tools import fileproto as fp


def _resp(flags: int, next_offset: int, total: int) -> bytes:
    return struct.pack("<BBHII", 1, flags, 0, next_offset, total)


class TestCopyProto(unittest.TestCase):
    def test_request_layout(self) -> None:
        self.assertEqual(
            fp.build_copy_req("sd0:/x", "host:/yz/", 0x01020304, max_bytes=0x1234, overwrite=True),
            b"\x01\x06\x00sd0:/x" + b"\x09\x00host:/yz/" + b"\x04\x03\x02\x01" + b"\x34\x12" + b"\x01",
        )
        self.assertEqual(fp.build_copy_req("a:/x", "b:/", 0, abort=True)[-1], 0x02)

    def test_request_validation(self) -> None:
        with self.assertRaises(ValueError):
            fp.build_copy_req("a:/x", "", 0)
        with self.assertRaises(ValueError):
            fp.build_copy_req("a:/x", "b:/", 0, max_bytes=0x10000)

    def test_response(self) -> None:
        r = fp.parse_copy_resp(_resp(0x01, 700, 700))
        self.assertTrue(r.done)
        self.assertFalse(r.exists)
        self.assertEqual((r.next_offset, r.total_bytes), (700, 700))
        self.assertTrue(fp.parse_copy_resp(_resp(0x02, 0, 0)).exists)


class _Bus:
    """Answers each request with the next reply; an exception in the list is raised."""

    def __init__(self, replies):
        self.replies = list(replies)
        self.requests: list[bytes] = []

    def attach(self, _ser, debug=False):
        return self

    def send_command_expect(self, *, payload, **_kw):
        self.requests.append(payload)
        reply = self.replies.pop(0)
        if isinstance(reply, BaseException):
            raise reply
        return types.SimpleNamespace(params=[0], payload=reply)


class TestCopyCommand(unittest.TestCase):
    def run_copy(self, replies):
        bus = _Bus(replies)
        args = types.SimpleNamespace(
            src="tnfs://h/a", dest="sd0:/", chunk=0, force=False, port="p", baud=1,
            debug=False, timeout=1, verbose=False,
        )
        with mock.patch.object(file_cli, "open_serial", lambda *a, **k: contextlib.nullcontext()), \
             mock.patch.object(file_cli, "FujiBusSession", lambda: bus), \
             contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()):
            return file_cli.cmd_copy(args), bus.requests

    def test_follows_next_offset_until_done(self) -> None:
        rc, reqs = self.run_copy([_resp(0, 500, 900), _resp(1, 900, 900)])
        self.assertEqual(rc, 0)
        self.assertEqual(reqs, [fp.build_copy_req("tnfs://h/a", "sd0:/", o) for o in (0, 500)])

    def test_existing_destination_is_refused(self) -> None:
        rc, reqs = self.run_copy([_resp(2, 0, 0)])
        self.assertEqual((rc, len(reqs)), (1, 1))

    def test_interrupt_aborts_the_copy(self) -> None:
        rc, reqs = self.run_copy([_resp(0, 500, 900), KeyboardInterrupt(), _resp(0, 0, 0)])
        self.assertEqual(rc, 130)
        self.assertEqual(reqs[-1], fp.build_copy_req("tnfs://h/a", "sd0:/", 500, abort=True))


if __name__ == "__main__":
    unittest.main()
