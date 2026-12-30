#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Jasem Mutlaq <mutlaqja@ikarustech.com>
# SPDX-License-Identifier: GPL-2.0-or-later
"""
Tests for the deep-sky catalog tool. They need the pykstars module and the packages in
requirements.txt, see README.md. No network access.

Run with:  python3 kstars/data/tools/catalogs/test-kscat.py
"""

import contextlib
import functools
import gzip
import hashlib
import http.server
import logging
import os
import sqlite3
import sys
import tarfile
import tempfile
import threading
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import builder  # noqa: E402
from lxml import etree  # noqa: E402
from catalogs import (  # noqa: E402
    AbellPlanetaryNebulae,
    Hickson,
    LyndsDark,
    Sharpless2,
    ThreeCRR,
)
from lib import dupe_set, utility  # noqa: E402
from lib.catalogfactory import Catalog, Factory  # noqa: E402
from pykstars import ObjectType  # noqa: E402


class Galaxies(Factory):
    meta = Catalog(
        id=901, name="Test Galaxies", precedence=1, version=1, license="CC0",
        maintainer="Tester <test@example.org>", image="galaxies.jpg",
    )

    def load_objects(self):
        yield self._make_catalog_object(
            type=ObjectType.GALAXY, ra=16.85, dec=32.41, magnitude=12.2, name="NGC 383", major_axis=1.6)
        yield self._make_catalog_object(
            type=ObjectType.GALAXY, ra=10.68, dec=41.27, magnitude=3.4, name="M 31", major_axis=178)


class Copies(Factory):
    """Has M 31 as well, and a radio source at the place of NGC 383 that is not a duplicate."""

    meta = Catalog(
        id=902, name="Test Copies", precedence=0.5, version=3, license="CC0",
        maintainer="Tester <test@example.org>",
    )

    def __post_init__(self):
        self._state = {"radio": []}

    def load_objects(self):
        self._state["radio"].append("3C 31")
        yield self._make_catalog_object(
            type=ObjectType.GALAXY, ra=10.69, dec=41.26, magnitude=4.4, name="Andromeda")
        yield self._make_catalog_object(
            type=ObjectType.RADIO_SOURCE, ra=16.85, dec=32.41, name="3C 31", flux=18.3, major_axis=45)

    def get_dublicates(self, query_fn, catalogs):
        for obj in query_fn(self.meta.id, "name = 'Andromeda'"):
            for other in query_fn(Galaxies.meta.id, f"trixel = {obj.trixel} AND name = 'M 31'"):
                yield {(self.meta.id, obj.hash), (Galaxies.meta.id, other.hash)}


def rows(path):
    with contextlib.closing(sqlite3.connect(path)) as db:
        db.row_factory = sqlite3.Row
        return {row["name"]: row for row in db.execute("SELECT * FROM cat")}


class BuildTest(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.folder = folder.name
        self.addCleanup(setattr, builder, "CATALOGS", builder.CATALOGS)
        builder.CATALOGS = [Galaxies, Copies]

    def build(self, release_dir=None):
        out = os.path.join(self.folder, "out")
        builder.build_catalogs(out, os.path.join(self.folder, "cache"), [], 2, release_dir)
        return out

    def test_objects_and_duplicates(self):
        out = self.build()
        galaxies = rows(os.path.join(out, "901_TestGalaxies_1.kscat"))
        copies = rows(os.path.join(out, "902_TestCopies_3.kscat"))

        self.assertEqual(set(galaxies), {"NGC 383", "M 31"})
        self.assertAlmostEqual(galaxies["M 31"]["ra"], 10.68)
        self.assertEqual(galaxies["M 31"]["type"], ObjectType.GALAXY.value)
        self.assertEqual(copies["3C 31"]["flux"], 18.3)
        self.assertIsNone(copies["3C 31"]["magnitude"])

        # Duplicates have the object id of the catalog with the highest precedence
        self.assertEqual(copies["Andromeda"]["oid"], galaxies["M 31"]["oid"])
        self.assertNotEqual(copies["3C 31"]["oid"], galaxies["NGC 383"]["oid"])

    def test_second_build_uses_the_cache(self):
        self.build()
        with self.assertLogs("builder", logging.INFO) as logs:
            catalog = builder.download_and_parse_stage(Copies(os.path.join(self.folder, "cache")))
        self.assertTrue(any("from cache" in line for line in logs.output), logs.output)
        self.assertEqual(catalog._state, {"radio": ["3C 31"]})

    def test_release_folder(self):
        release = os.path.join(self.folder, "release")
        os.makedirs(release)
        with open(os.path.join(release, "dso.xml"), "w") as f:
            f.write('<?xml version="1.0"?>\n<!DOCTYPE knewstuff SYSTEM "knewstuff.dtd">\n<knewstuff>'
                    "<stuff><name>Other</name><id>1</id></stuff>"
                    "<stuff><name>Old copies</name><id>902</id></stuff></knewstuff>")
        self.build(release)

        entries = etree.parse(os.path.join(release, "dso.xml")).getroot().findall("stuff")
        self.assertEqual([e.findtext("name") for e in entries], ["Other", "Test Copies", "Test Galaxies"])

        entry = entries[2]
        self.assertEqual(entry.findtext("preview"), "https://cdn.kde.org/edu/kstars/previews/galaxies.jpg")
        self.assertEqual(entry.findtext("payload"),
                         "https://cdn.kde.org/edu/kstars/901_TestGalaxies_1.kscat.tar.gz")
        package = os.path.join(release, "901_TestGalaxies_1.kscat.tar.gz")
        with open(package, "rb") as f:
            self.assertEqual(entry.findtext("checksum"), hashlib.md5(f.read()).hexdigest())
        self.assertAlmostEqual(float(entry.findtext("downloadsize1")), os.path.getsize(package) / 1024, 1)
        with tarfile.open(package) as tar:
            self.assertEqual(tar.getnames(), ["901_TestGalaxies_1.kscat"])

    def test_published_versions_are_not_packaged_again(self):
        release = os.path.join(self.folder, "release")
        os.makedirs(release)
        cdn = "https://cdn.kde.org/edu/kstars/"
        with open(os.path.join(release, "dso.xml"), "w") as f:
            f.write("<knewstuff>"
                    "<stuff><name>Published</name><checksum>abc</checksum><id>901</id>"
                    f"<payload>{cdn}901_TestGalaxies_1.kscat.tar.gz</payload></stuff>"
                    "<stuff><name>Old copies</name><id>902</id>"
                    f"<payload>{cdn}902_TestCopies_2.kscat.tar.gz</payload></stuff></knewstuff>")
        with self.assertLogs("builder", logging.WARNING) as logs:
            self.build(release)

        self.assertEqual(len(logs.output), 1)
        self.assertIn("901_TestGalaxies_1.kscat.tar.gz", logs.output[0])
        self.assertEqual(sorted(os.listdir(release)), ["902_TestCopies_3.kscat.tar.gz", "dso.xml"])
        published, copies = etree.parse(os.path.join(release, "dso.xml")).getroot().findall("stuff")
        self.assertEqual(published.findtext("name"), "Published")
        self.assertEqual(published.findtext("checksum"), "abc")
        self.assertEqual(copies.findtext("payload"), f"{cdn}902_TestCopies_3.kscat.tar.gz")


class CatalogListTest(unittest.TestCase):
    def test_ids_are_unique(self):
        ids = [catalog.meta.id for catalog in builder.CATALOGS]
        self.assertEqual(sorted(ids), sorted(set(ids)))
        self.assertGreaterEqual(len(ids), 7)
        self.assertIn(ThreeCRR.meta.id, ids)

    def test_every_catalog_has_a_license_and_a_source(self):
        for catalog in builder.CATALOGS:
            self.assertTrue(catalog.meta.license and catalog.meta.source, catalog.meta.name)


class SourceTest(unittest.TestCase):
    """Parse the first line of the sources: KStars needs J2000 coordinates and full diameters."""

    def parse(self, factory, source, content):
        with tempfile.TemporaryDirectory() as folder:
            catalog = factory(folder)
            data = getattr(catalog, source)
            path = os.path.join(folder, data.filename)
            with open(path, "wb") as f:
                f.write(content)
            data.path = path
            objects = list(catalog.load_objects())
        self.assertEqual(len(objects), 1)
        return objects[0]

    def check(self, obj, name, ra, dec, diameter):
        self.assertEqual(obj.name, name)
        self.assertAlmostEqual(obj.ra, ra, delta=0.002)
        self.assertAlmostEqual(obj.dec, dec, delta=0.002)
        self.assertAlmostEqual(obj.major_axis, diameter, delta=0.01)
        self.assertAlmostEqual(obj.minor_axis, diameter, delta=0.01)

    def test_lynds(self):
        # B1950 16 26.0 -16 00, 0.054 square degrees: a circle of 0.262 degrees
        line = b"   1 16 26.0   -16  0    .18 +21.82    .054 3  49    8  452\n"
        self.check(self.parse(LyndsDark, "ldn", line), "LDN 1", 247.2145, -16.1093, 15.733)

    def test_hickson(self):
        line = b"  1 002323+252629* S3 4 02.9 12.8 13.8       U248\n"
        self.check(self.parse(Hickson, "hick", line), "Hickson 1", 6.5008, 25.7181, 2.9)

    def test_sharpless(self):
        line = b"   13152 1903472 2021552480-2550001555492-255843 150323 1\n"
        self.check(self.parse(Sharpless2, "sh_2", gzip.compress(line)), "Sh2 1", 239.713, -26.121, 150)

    def test_abell(self):
        html = (b"<table><tr><th>ABELL</th><th>PNG# / OTHER</th><th>MAG1</th><th>SIZE</th><th>RA</th><th>DEC</th></tr>"
                b"<tr><td>21</td><td>205.1+14.2</td><td>10.3</td><td>10.3</td><td>07 29 04.5</td><td>+13 14 55</td></tr>"
                b"<tr><td>32</td><td>See Notes</td><td>15.0p</td><td>1</td><td>03 00 00</td><td>+10 00 00</td></tr>"
                b"</table>")
        self.check(self.parse(AbellPlanetaryNebulae, "abell", html), "Abell 21", 112.2688, 13.2486, 10.3)

    def test_three_crr(self):
        header = (
            b"3CRR name IAU name 178-MHz flux FR class RA           DEC          "
            b"Type LAS   V magnitude Radio RA     Radio DEC    New IAU name \n"
            b"---------------------------------------------------------------------"
            b"------------------------------------------------------------\n"
        )
        ngc6251 = (
            b"NGC6251   1637+826 11.6         1        16 37 56.800 +82 38 17.40 0    "
            b"3940  --          16 32 31.946 +82 32 16.36 J1632+825    \n"
        )
        obj = self.parse(ThreeCRR, "table", header + ngc6251)
        self.assertEqual(obj.name, "3CRR NGC 6251")
        self.assertEqual(obj.long_name, "3CRR NGC6251")
        self.assertEqual(obj.catalog_identifier, "J1632+825")
        self.assertEqual(obj.type, ObjectType.RADIO_SOURCE)
        self.assertAlmostEqual(obj.ra, 248.1331, delta=0.002)
        self.assertAlmostEqual(obj.dec, 82.5379, delta=0.002)
        self.assertAlmostEqual(obj.major_axis, 65.6667, delta=0.01)
        self.assertIsNone(obj.minor_axis)
        self.assertIsNone(obj.magnitude)
        self.assertAlmostEqual(obj.flux, 11.6, places=4)

        m82 = (
            b"3C231     0951+699 15.9         1        09 51 44.200 +69 55 00.03 0    "
            b"--    8.39        09 55 52.923 +69 40 46.14 J0955+696    \n"
        )
        point_obj = self.parse(ThreeCRR, "table", header + m82)
        self.assertEqual(point_obj.name, "3C 231")
        self.assertIsNone(point_obj.major_axis)
        self.assertIsNone(point_obj.magnitude)
        self.assertAlmostEqual(point_obj.flux, 15.9, places=4)


class DownloadTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.www = tempfile.TemporaryDirectory()
        for name, text in (("data.dat", "1 2 3\n"), ("page.html", "<html>moved</html>")):
            with open(os.path.join(cls.www.name, name), "w") as f:
                f.write(text)

        class Handler(http.server.SimpleHTTPRequestHandler):
            def log_message(self, *args):
                pass

        cls.server = http.server.ThreadingHTTPServer(
            ("127.0.0.1", 0), functools.partial(Handler, directory=cls.www.name))
        threading.Thread(target=cls.server.serve_forever, daemon=True).start()
        cls.url = "http://127.0.0.1:%d/" % cls.server.server_port

    @classmethod
    def tearDownClass(cls):
        cls.server.shutdown()
        cls.server.server_close()
        cls.www.cleanup()

    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.folder = folder.name
        logging.disable(logging.WARNING)
        self.addCleanup(logging.disable, logging.NOTSET)

    def test_mirror_is_used_when_the_first_url_fails(self):
        data = utility.DownloadData(self.url + "gone.dat", filename="x.dat", mirrors=[self.url + "data.dat"])
        utility.download(self.folder, [data])
        with data.open() as f:
            self.assertEqual(f.read(), "1 2 3\n")

    def test_failed_download_leaves_no_file(self):
        # A leftover file would be taken for a cached download by the next build
        for name in ("gone.dat", "page.html"):
            with self.subTest(name), self.assertRaises(RuntimeError):
                utility.download(self.folder, [utility.DownloadData(self.url + name, filename="x.dat")])
            self.assertEqual(os.listdir(self.folder), [])

    def test_cds_file(self):
        data = utility.cds_file("VII/20/catalog.dat.gz")
        self.assertEqual(data.filename, "catalog.dat.gz")
        self.assertEqual(data.mirrors, ["https://vizier.cfa.harvard.edu/ftp/cats/VII/20/catalog.dat.gz"])


class HelperTest(unittest.TestCase):
    def test_byte_reader(self):
        # Columns are numbered from 1 and both ends are included, as in VizieR ReadMe files
        reader = utility.ByteReader(b"  12 -3.5 name ")
        self.assertEqual(reader.get(1, 4, int), 12)
        self.assertEqual(reader.get(6, 9, float), -3.5)
        self.assertEqual(reader.get(11, 15), "name")

    def test_duplicates_are_merged(self):
        dupes = dupe_set.DupeContainter()
        dupes.add_many([{(1, b"a"), (2, b"b")}, {(3, b"c"), (4, b"d")}, {(2, b"b"), (5, b"e")}])
        self.assertEqual(dupes.dupes, [{(1, b"a"), (2, b"b"), (5, b"e")}, {(3, b"c"), (4, b"d")}])


if __name__ == "__main__":
    unittest.main()
