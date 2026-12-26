# SPDX-FileCopyrightText: 2020-2021 Valentin Boettcher <hiro@protagon.space>
# SPDX-License-Identifier: GPL-2.0-or-later

"""The build stages: download and parse, deduplicate, dump, package."""

from lib import catalogsdb, catalogfactory, dupe_set
import inspect
import logging
import tempfile
import catalogs
from typing import Sequence, List, Optional, Iterator, Dict
from pathlib import Path
import click
import pandas
import os.path
from dataclasses import asdict
from functools import partial
from concurrent.futures import ProcessPoolExecutor
from contextlib import contextmanager
import shutil
import tarfile
import hashlib
import datetime
from lxml import etree

logger = logging.getLogger(__name__)

#: Where KStars downloads its data from, see release-kns-data.py
CDN = "https://cdn.kde.org/edu/kstars/"

CATALOGS = [
    cat
    for (item, cat) in catalogs.__dict__.items()
    if not item.startswith("__")
    if hasattr(cat, "meta")
    and hasattr(cat, "__bases__")
    and catalogfactory.Factory in inspect.getmro(cat)
]


def get_catalogs_df() -> pandas.DataFrame:
    cats = []
    for catalog in CATALOGS:
        meta = dict(asdict(catalog.meta))
        meta["filename"] = catalogfactory.catalog_dirname(catalog.meta) + ".kscat"
        cats.append(meta)
    return pandas.DataFrame(cats)


def list_catalogs(html: bool) -> None:
    """List all available catalogs. Optionally as `html`"""
    df = get_catalogs_df()  # hack for printing tables

    if html:
        click.echo(
            df[["id", "name", "precedence", "description", "author", "source"]]
            .sort_values(by="id", ascending=True)
            .to_html(index=False, escape=False)
        )
    else:
        click.echo(
            df[["id", "name", "precedence"]]
            .sort_values(by="id", ascending=True)
            .to_string(index=False)
        )


def print_catalog_info(catalog_id: int) -> None:
    """Print the catalog metadata for the catalog with id `catalog_id`."""

    for catalog in CATALOGS:
        if catalog.meta.id == catalog_id:
            for key, val in asdict(catalog.meta).items():
                click.echo(f"{key}={val}")

            return


def worker_pool(nproc: int) -> ProcessPoolExecutor:
    """Worker processes that log like this one.

    Unlike `multiprocessing.Pool`, this raises an error if a worker crashes."""
    level = logging.getLogger().getEffectiveLevel()
    return ProcessPoolExecutor(
        nproc, initializer=partial(logging.basicConfig, level=level)
    )


@contextmanager
def temp_db() -> Iterator[catalogsdb.CatalogsDB]:
    db_file = tempfile.NamedTemporaryFile()
    db = catalogsdb.CatalogsDB(db_file.name)

    yield db

    del db
    db_file.close()


def download_and_parse_stage(catalog: catalogfactory.Factory) -> catalogfactory.Factory:
    logger.info(f"Getting data for the catalog '{catalog.meta.name}'.")
    catalog.get_data()

    cache_path = catalog.catalog_cache_filename
    if os.path.isfile(cache_path) and catalog.is_fresh(cache_path):
        logger.info(f"Using '{catalog.meta.name}' from cache.")
    else:
        logger.info(
            f"Registering the catalog '{catalog.meta.name}' in a temporary db and parsing."
        )

        with temp_db() as db:
            db.register_catalog(catalog.meta)
            db.insert_objects(catalog.load_objects())
            catalog.save_state()  # first, a cached catalog must have its state
            db.dump_catalog(catalog.meta.id, catalog.catalog_cache_filename)

    return catalog


def get_dupes_from_catalog(
    catalog: catalogfactory.Factory, db_path: str, metas: Dict[int, catalogsdb.Catalog]
) -> List[dupe_set.DupeSet]:
    db = catalogsdb.CatalogsDB(db_path)
    return list(catalog.get_dublicates(db.retrieve_objects, metas))


def dedupe_stage(
    catalogs: List[catalogfactory.Factory], db: catalogsdb.CatalogsDB, nproc: int
) -> None:
    logger.info("Deduplicating.")

    container = dupe_set.DupeContainter()
    metas = {catalog.meta.id: catalog.meta for catalog in catalogs}

    tempfiles = [tempfile.NamedTemporaryFile() for _ in catalogs]
    for f in tempfiles:
        shutil.copy(db.filename, f.name)

    with worker_pool(nproc) as p:
        dupes = list(
            p.map(
                get_dupes_from_catalog,
                catalogs,
                [f.name for f in tempfiles],
                [metas] * len(catalogs),
            )
        )

    for f in tempfiles:
        f.close()

    for cat_dupes in dupes:
        container.add_many(cat_dupes)

    precedence_ordered = [
        catalog.meta.id
        for catalog in sorted(
            CATALOGS, key=lambda cat: (cat.meta.precedence, -cat.meta.id), reverse=True
        )
    ]

    db.process_dupes(container.dupes, precedence_ordered)


def dump_stage(
    catalogs: List[catalogfactory.Factory],
    db: catalogsdb.CatalogsDB,
    out_dir: str,
    timestamp: datetime.datetime,
) -> None:
    """Dump the catalogs into individual files."""
    logger.info("Dumping the catalogs.")

    for catalog in catalogs:
        path = out_dir + "/" + catalog.filename
        logger.info(
            f"Dumping contents of the catalog '{catalog.meta.name}' into '{path}'."
        )
        catalog.meta.timestamp = timestamp
        db.update_catalog_meta(catalog.meta)
        db.dump_catalog(catalog.meta.id, path)


def build_catalogs(
    out_dir: str,
    cache_dir: str,
    ids: Sequence[int],
    nproc: int,
    release_dir: Optional[str],
) -> None:
    """Build catalogs. Either all catalogs or just the catalogs with an id
    in `ids`"""

    Path(out_dir).mkdir(parents=True, exist_ok=True)
    Path(cache_dir).mkdir(parents=True, exist_ok=True)

    enabled_catalogs = []
    loaded_ids = []
    for catalog_class in CATALOGS:
        catalog = catalog_class(cache_dir)

        id = catalog.meta.id
        if len(ids) == 0 or id in ids:
            enabled_catalogs.append(catalog)

            if id in loaded_ids:
                raise RuntimeError(
                    f"""Could not initialize the
catalog '{catalog.meta.name}' The id {id} is already
in use!"""
                )

            loaded_ids.append(id)

    num_cats = len(enabled_catalogs)
    if num_cats < 1:
        raise RuntimeError("No catalogs to build!")

    nproc = min(num_cats, nproc)

    with worker_pool(nproc) as p:
        enabled_catalogs = list(p.map(download_and_parse_stage, enabled_catalogs))

    now = datetime.datetime.now()
    with temp_db() as db:
        for catalog in enabled_catalogs:
            logger.info(f"Loading the catalog '{catalog.meta.name}'.")
            db.import_catalog(catalog.catalog_cache_filename, True)

        db.compile_master_catalog()
        dedupe_stage(enabled_catalogs, db, nproc)

        db.compile_master_catalog()
        dump_stage(enabled_catalogs, db, out_dir, now)

    if release_dir:
        package_catalogs(enabled_catalogs, out_dir, release_dir)


def package_catalogs(
    catalogs: List[catalogfactory.Factory], out_dir: str, release_dir: str
) -> None:
    """Pack the built catalogs into `release_dir` and list them in its dso.xml.

    Entries of an existing dso.xml (see `release-kns-data.py fetch`) are kept,
    unless they have the id of one of the `catalogs`.

    Catalogs whose version is already listed there are skipped, because a
    published file must never be replaced."""

    Path(release_dir).mkdir(parents=True, exist_ok=True)
    xmlpath = os.path.join(release_dir, "dso.xml")

    if os.path.isfile(xmlpath):
        parser = etree.XMLParser(remove_blank_text=True, load_dtd=False)
        stuff = etree.parse(xmlpath, parser).getroot()
    else:
        stuff = etree.Element("knewstuff")

    for catalog in catalogs:
        payload = catalog.filename + ".tar.gz"
        old = [
            e for e in stuff.findall("stuff") if e.findtext("id") == str(catalog.meta.id)
        ]
        if any(e.findtext("payload") == CDN + payload for e in old):
            logger.warning(
                f"Skipping {payload}: dso.xml already lists it. "
                "Raise the version of the catalog to publish a change."
            )
            continue

        tarpath = os.path.join(release_dir, payload)
        with tarfile.open(tarpath, "w:gz") as tar:
            tar.add(os.path.join(out_dir, catalog.filename), arcname=catalog.filename)

        meta = catalog.meta
        entry = etree.Element("stuff")
        etree.SubElement(entry, "name").text = meta.name
        etree.SubElement(entry, "type").text = "kstars/data"
        # BUG: knewstuff can't handle emails apparently
        etree.SubElement(entry, "author").text = meta.maintainer_name
        etree.SubElement(entry, "license").text = meta.license
        etree.SubElement(entry, "summary", lang="en").text = meta.description
        etree.SubElement(entry, "version").text = str(meta.timestamp.timestamp())
        etree.SubElement(entry, "release").text = "1"
        etree.SubElement(entry, "releasedate").text = meta.timestamp.strftime(
            "%Y-%m-%d"
        )
        # KNewStuff sizes are in KiB
        etree.SubElement(entry, "downloadsize1").text = str(
            round(os.path.getsize(tarpath) / 1024, 1)
        )
        etree.SubElement(entry, "checksum", type="md5").text = hashlib.md5(
            Path(tarpath).read_bytes()
        ).hexdigest()
        etree.SubElement(entry, "category").text = "dso"
        etree.SubElement(entry, "id").text = str(meta.id)
        if meta.image:
            etree.SubElement(entry, "preview").text = f"{CDN}previews/{meta.image}"
        etree.SubElement(entry, "payload", lang="en").text = CDN + payload

        if old:
            stuff.replace(old[0], entry)
        else:
            stuff.append(entry)

    logger.info(f"Writing knewstuff xml to: {xmlpath}")
    with open(xmlpath, "wb") as f:
        f.write(
            etree.tostring(
                stuff,
                encoding="UTF-8",
                xml_declaration=True,
                pretty_print=True,
                doctype='<!DOCTYPE knewstuff SYSTEM "knewstuff.dtd">',
            )
        )
