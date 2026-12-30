# SPDX-FileCopyrightText: 2026 Madhur Dhillon <madhurdhillon7@gmail.com>
# SPDX-License-Identifier: GPL-2.0-or-later

"""Revised Third Cambridge Catalogue of Radio Sources (3CRR) parsed directly
from https://3crr.extragalactic.info/cgi/ascii?1,2,4,7,9,10,11,12,18,23,24,25
"""

import re
from astropy import units as u
from astropy.coordinates import Angle

from lib.catalogfactory import Factory, Catalog
from lib.utility import DownloadData
from pykstars import ObjectType

_3CRR_URL = "https://3crr.extragalactic.info/cgi/ascii?1,2,4,7,9,10,11,12,18,23,24,25"


def _format_3crr_name(raw_name: str) -> str:
    formatted = re.sub(r"^(3C|4C|NGC|DA)(\d)", r"\1 \2", raw_name)
    # Disambiguate entries named after NGC host galaxies (NGC 6109, NGC 6251, NGC 7385)
    # so exact optical searches continue returning OpenNGC galaxies first.
    if formatted.startswith("NGC "):
        return f"3CRR {formatted}"
    return formatted


class ThreeCRR(Factory):
    meta = Catalog(
        id=8,
        name="3CRR Radio Sources",
        author="Laing, R. A., Riley, J. M., & Longair, M. S. (1983)",
        maintainer="KStars Developers <kstars-devel@kde.org>",
        # Confirmed CC-BY-4.0 by 3CRR maintainer Martin Hardcastle via email on 2026-12-29.
        license="CC-BY-4.0",
        description="""The Revised Third Cambridge Catalogue of Radio Sources (3CRR)
contains all 173 extragalactic radio sources in the northern sky
(&delta; &ge; +10&deg;, |b| &ge; 10&deg;) with 178-MHz flux density
S<sub>178</sub> &ge; 10.9 Jy (Roger, Costain &amp; Bridle 1973 flux scale,
following Laing &amp; Peacock 1980). Positions are J2000 radio coordinates,
fluxes are in Jy at 178 MHz, and major axes correspond to the largest
angular size (LAS) in arcminutes.""",
        source="<a href='https://3crr.extragalactic.info/'>3CRR Catalogue (Laing, Riley &amp; Longair)</a>",
        precedence=0.2,
        version=1,
        colors={
            "default": "#ff9e44",
            "night.colors": "#ff8c42",
        },
        image="3crr.jpg",
    )

    def __post_init__(self):
        self.table = DownloadData(
            filename="3crr.txt",
            url=_3CRR_URL,
        )

    def get_data(self):
        self.download_cached(self.table)

    def load_objects(self):
        with self.table.open("r", encoding="utf-8") as cat:
            lines = cat.read().splitlines()

        # Skip header line and dashed separator line
        for line in lines[2:]:
            cols = line.split()
            if len(cols) < 20:
                continue

            raw_name = cols[0]
            flux_jy = float(cols[2])
            las_str = cols[11]
            ra_str = f"{cols[13]} {cols[14]} {cols[15]}"
            dec_str = f"{cols[16]} {cols[17]} {cols[18]}"
            new_iau = cols[19]

            ra_deg = Angle(ra_str, unit=u.hourangle).degree
            dec_deg = Angle(dec_str, unit=u.degree).degree
            major_axis_arcmin = float(las_str) / 60.0 if las_str != "--" else None

            display_name = _format_3crr_name(raw_name)
            long_name = f"3CRR {raw_name}"

            # Intentionally keep optical host galaxies (e.g. NGC 383 = 3C 31,
            # M 87 = 3C 274, NGC 1275 = 3C 84) distinct from OpenNGC rather than
            # linking them via get_dublicates(), so OpenNGC does not shadow radio
            # entries out of RADIO_SOURCE queries or SkyMap rendering.
            yield self._make_catalog_object(
                type=ObjectType.RADIO_SOURCE,
                ra=ra_deg,
                dec=dec_deg,
                magnitude=None,
                flux=flux_jy,
                name=display_name,
                long_name=long_name,
                catalog_identifier=new_iau,
                major_axis=major_axis_arcmin,
                minor_axis=None,
            )
