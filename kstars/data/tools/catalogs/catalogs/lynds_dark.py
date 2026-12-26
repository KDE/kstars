# SPDX-FileCopyrightText: 2020-2023 Valentin Boettcher <hiro@protagon.space>
# SPDX-License-Identifier: GPL-2.0-or-later

"""The Lynds' Catalogue of Dark Nebulae (LDN) straight from
https://cdsarc.unistra.fr/viz-bin/cat/VII/7A
"""

from lib.catalogfactory import Factory, Catalog
from lib.utility import cds_file, ByteReader

from astropy import units as u
from astropy.time import Time
from astropy.coordinates import SkyCoord
from astropy.coordinates import FK4, FK5
import math
from pykstars import ObjectType


class LyndsDark(Factory):
    meta = Catalog(
        id=6,
        name="Lynds' Catalogue of Dark Nebulae",
        maintainer="Jasem Mutlaq <mutlaqja@ikarustech.com>",
        license="Free for non-commercial and/or educational use",
        author="Lynds B.T.",
        description="""This catalog is an updated version from the published version. The
catalog was based on the red and blue prints of the National
Geographic - Palomar Observatory Sky Atlas. The catalog contains
positions, both equatorial and galactic for the centers of dark
nebulae.""",
        source="<a href='https://cdsarc.unistra.fr/viz-bin/cat/VII/7A'>CDS</a>",
        precedence=1,
        version=2,
        image="lynds.jpg",
        colors={"default": "#d3d3d3"},
    )

    def __post_init__(self):
        self.ldn = cds_file("VII/7A/ldn", filename="ldn.dat")

    def get_data(self):
        self.download_cached(self.ldn)

    def load_objects(self):
        with self.ldn.open("rb") as cat:
            frame = FK4(equinox=Time("B1950"))
            fk5_2000 = FK5(equinox=Time(2000, format="jyear"))

            for line in cat.readlines():
                reader = ByteReader(line)
                cat_nr = reader.get(51, 54)
                coords = SkyCoord(
                    ra=(reader.get(6, 7, int) + reader.get(9, 12, float) * 1 / 60)
                    * u.hourangle,
                    dec=(
                        (-1 if reader.get(16, 16) == "-" else 1)
                        * (
                            reader.get(17, 18, int) * u.degree
                            + reader.get(20, 21, int) * u.arcmin
                        )
                    ),
                    frame=frame,
                )

                coords = coords.transform_to(fk5_2000)
                # The diameter in arcminutes of a circle with the area of the cloud
                diameter = 2 * math.sqrt(reader.get(37, 43, float) / math.pi) * 60

                name = f"LDN {reader.get(1, 4)}"

                yield self._make_catalog_object(
                    type=ObjectType.DARK_NEBULA,
                    ra=coords.ra.degree,
                    dec=coords.dec.degree,
                    name=name,
                    major_axis=diameter,
                    minor_axis=diameter,
                    catalog_identifier=cat_nr,
                )
