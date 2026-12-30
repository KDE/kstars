#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 KStars Developers
# SPDX-License-Identifier: GPL-2.0-or-later
"""
Tests for release-kns-data.py. They use a local server in place of the KDE CDN.

Run with:  python3 kstars/data/tools/test-release-kns-data.py
"""
import contextlib
import http.server
import importlib.util
import io
import os
import shlex
import tempfile
import threading
import unittest
from unittest import mock

SCRIPT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "release-kns-data.py")
spec = importlib.util.spec_from_file_location("release_kns_data", SCRIPT)
kns = importlib.util.module_from_spec(spec)
spec.loader.exec_module(kns)

CURRENT = b"<knewstuff><!-- current --></knewstuff>"
OUTDATED = b"<knewstuff><!-- outdated --></knewstuff>"


class CachingCdn(http.server.BaseHTTPRequestHandler):
    """Returns an outdated copy of each file, unless the URL has a query."""

    def do_GET(self):
        data = CURRENT if "?" in self.path else OUTDATED
        self.send_response(200)
        self.send_header("Content-Type", "application/xml")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def log_message(self, *args):
        pass


class ReleaseTest(unittest.TestCase):
    def setUp(self):
        server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), CachingCdn)
        threading.Thread(target=server.serve_forever, daemon=True).start()
        self.addCleanup(server.server_close)
        self.addCleanup(server.shutdown)
        patch = mock.patch.object(kns, "CDN", "http://127.0.0.1:%d/" % server.server_port)
        patch.start()
        self.addCleanup(patch.stop)
        folder = tempfile.TemporaryDirectory(prefix="kns release ")
        self.addCleanup(folder.cleanup)
        self.folder = folder.name

    def write(self, name, data):
        path = os.path.join(self.folder, name)
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "wb") as f:
            f.write(data)
        return path

    def run_tool(self, *args):
        out = io.StringIO()
        with mock.patch("sys.argv", ["release-kns-data.py", *args]), contextlib.redirect_stdout(out):
            code = kns.main()
        return code, out.getvalue()

    def test_fetch_gets_the_current_lists(self):
        self.assertEqual(self.run_tool("fetch", self.folder)[0], 0)
        for name in kns.CATALOGS:
            with open(os.path.join(self.folder, name), "rb") as f:
                self.assertEqual(f.read(), CURRENT)

    def test_prepare_compares_with_the_current_list(self):
        self.write("dso.xml", CURRENT)
        code, out = self.run_tool("prepare", "--no-sign", self.folder)
        self.assertEqual(code, 0)
        self.assertIn("Nothing to publish.", out)

    def test_prepare_prints_one_upload_command(self):
        entry = "<stuff><name>A</name><preview>%spreviews/a.jpg</preview><payload>%sa.tar.gz</payload></stuff>"
        dso = self.write("dso.xml", ("<knewstuff>" + entry % (kns.CDN, kns.CDN) + "</knewstuff>").encode())
        payload = self.write("a.tar.gz", b"payload")
        preview = self.write("previews/a.jpg", b"preview")

        def sign(command, check):
            with open(command[command.index("-o") + 1], "wb") as f:
                f.write(b"signature")

        with mock.patch.object(kns.subprocess, "run", side_effect=sign):
            code, out = self.run_tool("prepare", self.folder)
        self.assertEqual(code, 0)
        self.assertEqual(out.count("kdecp"), 1)

        # What a shell makes of the command, which ends at the next empty line
        command = shlex.split(out[out.index("kdecp"):].split("\n\n")[0])
        self.assertEqual(command, ["kdecp", payload, payload + ".sig", preview, preview + ".sig",
                                   dso, dso + ".sig", kns.UPLOAD])


if __name__ == "__main__":
    unittest.main()
