# Deep-sky catalog tool

Builds the optional deep-sky catalogs (`.kscat` files) that KStars offers for download in
*Data → Download New Data* and *Settings → Manage DSO Catalogs*. Each catalog is a Python module in
[`catalogs/`](catalogs) that downloads, parses and optionally deduplicates one published catalog.

The tool was written by Valentin Boettcher and imported from
<https://invent.kde.org/vboettcher/kstars-catalogs> (commit `d6fd3276`).

| id | Catalog | Module |
|---|---|---|
| 1 | OpenNGC | `open_ngc.py` |
| 2 | NGC IC (Steinicke) | `ngcic_steinicke.py` |
| 3 | Abell Planetary Nebulae | `abell_planetary_nebulae.py` |
| 4 | Sharpless HII region Catalog | `sharpless_2.py` |
| 5 | Hickson Compact Groups | `hickson_compact_groups.py` |
| 6 | Lynds' Catalogue of Dark Nebulae | `lynds_dark.py` |
| 8 | 3CRR Radio Sources | `three_crr.py` |

## Setup

The tool uses the `pykstars` bindings ([`kstars/python`](../../../python)), so that the catalogs always match
the database code of KStars. They need all of KStars to be compiled as position-independent code, so use a
separate build folder:

```bash
cmake -B /var/tmp/kstars-pykstars -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF \
      -DBUILD_PYKSTARS=ON -DCCACHE_SUPPORT=ON
ninja -C /var/tmp/kstars-pykstars -j8 pykstars
export PYTHONPATH=/var/tmp/kstars-pykstars/kstars/python

python3 -m venv /var/tmp/kscat-venv      # with the Python version that pykstars was built for
/var/tmp/kscat-venv/bin/pip install -r kstars/data/tools/catalogs/requirements.txt
```

## Usage

The output and cache folders are relative to the current folder by default, so run it outside the source tree:

```bash
kscat="/var/tmp/kscat-venv/bin/python <kstars>/kstars/data/tools/catalogs/kscat.py"

$kscat list-catalogs
$kscat build                  # all catalogs, into out/
$kscat build -c 1 -c 5        # only OpenNGC and Hickson
$kscat clean --cache-only     # drop downloads and parsed catalogs
```

Build all catalogs for a release: duplicates are only found among the catalogs that are built together. To try a
catalog, import the `.kscat` file in *Settings → Manage DSO Catalogs*.

To publish catalogs on the KDE CDN, use [`release-kns-data.py`](../release-kns-data.py):

```bash
release-kns-data.py fetch /var/tmp/kns
$kscat build --release-dir /var/tmp/kns      # adds the packages and updates their entries in dso.xml
release-kns-data.py prepare /var/tmp/kns
```

Catalogs whose version is already listed in `dso.xml` are skipped, since a published file must never be replaced. To
publish a change, raise `version` in the `meta` of the catalog.

The preview images are not stored here. `image` names a file in <https://cdn.kde.org/edu/kstars/previews/>; put the
image of a new catalog in the `previews` folder of the release folder.

## Tests

`python3 test-kscat.py`, with the setup above. It does not use the network.

## Adding a catalog

1. Create a module in `catalogs/` with a class derived from `lib.catalogfactory.Factory`, and import the class in
   `catalogs/__init__.py`. `hickson_compact_groups.py` is a good example.
2. Set `meta`:
   - `id`: a new number, higher than all others. Add it to the table above. Never reuse one, because KStars
     replaces an installed catalog that has the same id. 7 is taken by a proposed PGC catalog
     (vboettcher/kstars-catalogs!3).
   - `version`: increase it with each published change.
   - `precedence`: from 0 to 1. If an object is in several catalogs, KStars shows the one with the highest precedence.
   - `license` and `source`: check that the license lets us redistribute the data.
3. Implement the stages:
   - `get_data()` downloads the source files with `download_cached()`. Use `cds_file()` for VizieR catalogs.
     Do not add source data to the KStars repository.
   - `load_objects()` yields one `_make_catalog_object()` per object. Coordinates are **J2000 degrees**, the axes are the
     **full diameters in arcminutes**.
   - `get_dublicates()` (optional) yields sets of `(catalog id, object hash)` that are the same physical object.
4. Data that `get_dublicates()` needs from `load_objects()` must go into `self._state`, because parsing is skipped when
   the catalog is cached. The cache of a catalog is dropped when its module changes; use `clean` after changing `lib/`.

### Deduplication

Objects marked as duplicates get the same object id, and KStars then shows only the entry of the catalog with the
highest precedence. Do not deduplicate objects that should both be visible: a radio source that shares its id with its
host galaxy would hide the galaxy, or be hidden by it.
