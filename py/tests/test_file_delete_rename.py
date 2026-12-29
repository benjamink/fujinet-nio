from __future__ import annotations

import contextlib
import io
import types
import unittest
from unittest import mock

from fujinet_tools import file as file_cli
from fujinet_tools import fileproto as fp


class TestDeleteRenameProto(unittest.TestCase):
    def test_request_layout(self) -> None:
        self.assertEqual(fp.build_delete_req("sd0:/x"), b"\x01\x06\x00sd0:/x\x00")
        self.assertEqual(fp.build_delete_req("sd0:/x", directory=True), b"\x01\x06\x00sd0:/x\x01")
        self.assertEqual(
            fp.build_rename_req("sd0:/x", "sd0:/yz"), b"\x01\x06\x00sd0:/x" + b"\x07\x00sd0:/yz"
        )
        with self.assertRaises(ValueError):
            fp.build_rename_req("sd0:/x", "")

    def test_rename_response(self) -> None:
        self.assertTrue(fp.parse_rename_resp(b"\x01\x00\x00\x00"))
        self.assertFalse(fp.parse_rename_resp(b"\x01\x01\x00\x00"))


class TestDeleteRenameCommands(unittest.TestCase):
    def run_cmd(self, fn, status: int, payload: bytes, **extra) -> int:
        bus = mock.Mock()
        bus.attach.return_value = bus
        bus.send_command_expect.return_value = types.SimpleNamespace(params=[status], payload=payload)
        args = types.SimpleNamespace(uri="sd0:/a", port="p", baud=1, debug=False, timeout=1, **extra)
        with mock.patch.object(file_cli, "open_serial", lambda *a, **k: contextlib.nullcontext()), \
             mock.patch.object(file_cli, "FujiBusSession", lambda: bus), \
             contextlib.redirect_stderr(io.StringIO()) as self.err:
            return fn(args)

    def test_exit_codes(self) -> None:
        ok = b"\x01\x00\x00\x00"
        self.assertEqual(self.run_cmd(file_cli.cmd_delete, 0, ok, dir=False), 0)
        self.assertEqual(self.run_cmd(file_cli.cmd_delete, 5, b"", dir=False), 1)
        self.assertNotIn("mounted", self.err.getvalue())
        self.assertEqual(self.run_cmd(file_cli.cmd_delete, 3, b"", dir=False), 1)
        self.assertIn("DeviceBusy(3): a disk image is mounted", self.err.getvalue())
        self.assertEqual(self.run_cmd(file_cli.cmd_rename, 0, ok, dest="sd0:/b"), 0)
        self.assertEqual(self.run_cmd(file_cli.cmd_rename, 0, b"\x01\x01\x00\x00", dest="sd0:/b"), 1)


if __name__ == "__main__":
    unittest.main()
