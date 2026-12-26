# SPDX-FileCopyrightText: 2020-2021 Valentin Boettcher <hiro@protagon.space>
# SPDX-License-Identifier: GPL-2.0-or-later

import logging
import requests
import dataclasses
import os
import os.path
from typing import Iterable, Callable, TypeVar, Union, Optional, Sequence
from pathlib import Path

logger = logging.getLogger(__name__)


@dataclasses.dataclass
class DownloadData:
    """Holds information about downloadable data.  Usually the user
    supplies :class:`.filename` and :class:`.url` and the path is then
    supplied programatically by :func:`download` or
    :func:`lib.catalogfactory.Factory.download_cached`.
    """

    url: str  #: the url where the file shall be downloaded from
    filename: Optional[str] = None  #: the filename that the file shall be saved under
    mirrors: Sequence[str] = ()  #: other urls of the same file, tried in order
    _path: str = ""

    def __post_init__(self):
        if self.filename is None:
            self.filename = self.url.split("/")[-1]

    @property
    def path(self) -> str:
        """The path to the downloaded file.

        :raises RuntimeError: when the file does not exist (both at
                              assignment and at retrieval)
        """
        if self._path == "":
            raise RuntimeError(f"{self.url} is not yet downloaded.")

        return self._path

    @path.setter
    def path(self, value: str):
        """Assigns path to the downloaded file.

        :raises RuntimeError: when the file does not exist
        """
        if not os.path.isfile(value):
            raise RuntimeError(f"{value} does not exist.")

        self._path = value

    def open(self, *args, **kwargs):
        """Open the downloaded file (if it exists).

        Corresponds to the built-in :func:`io.open` with the first argument presupplied."""
        return open(self.path, *args, **kwargs)


def cds_file(path: str, filename: Optional[str] = None) -> DownloadData:
    """A file of a VizieR catalog, e.g. ``VII/20/catalog.dat.gz``, from the CDS or
    from its mirror at the CfA."""
    return DownloadData(
        url=f"https://cdsarc.cds.unistra.fr/ftp/{path}",
        mirrors=[f"https://vizier.cfa.harvard.edu/ftp/cats/{path}"],
        filename=filename,
    )


def fetch(url: str, filepath: str) -> None:
    """Downloads ``url`` to ``filepath``, which is only written on success.

    :raises requests.RequestException: when the download fails
    :raises RuntimeError: when the server returns a web page instead of the file
    """
    partial = filepath + ".part"

    with requests.get(url, stream=True, timeout=60) as response:
        response.raise_for_status()
        if "text/html" in response.headers.get(
            "Content-Type", ""
        ) and not filepath.endswith((".htm", ".html")):
            raise RuntimeError(f"{url} returned a web page, not a file")

        with open(partial, "wb") as f:
            for part in response.iter_content(1 << 16):
                f.write(part)

    os.replace(partial, filepath)


def download(download_dir: str, download_data: Iterable[DownloadData]):
    """Downloads a file from :class:`DownloadData.url`, or else from one of its
    ``mirrors``, for each member of ``download_data`` and saves it in the
    ``download_dir``.

    This function also sets :class:`DownloadData.path` to the downloaded file.

    :raises RuntimeError: when no url of a file works
    """

    Path(download_dir).mkdir(parents=True, exist_ok=True)

    for data in download_data:
        filepath = os.path.join(download_dir, data.filename)
        errors = []

        for url in (data.url, *data.mirrors):
            logger.info(f"Downloading: {url}")
            try:
                fetch(url, filepath)
                break
            except (requests.RequestException, RuntimeError) as error:
                logger.warning(f"Download failed: {error}")
                errors.append(str(error))
        else:
            raise RuntimeError(
                f"Could not download {data.filename}: " + "; ".join(errors)
            )

        data.path = filepath


T = TypeVar("T")


class ByteReader:
    """A utility class to read from binary files where each data field
    corresponds to a byte range in a line."""

    def __init__(self, line: bytes):
        """:param line: The line to be parsed."""
        self._line = line

    def get(
        self,
        begin: int,
        end: int,
        d_type: Callable[[bytes], Union[T, str]] = lambda b: b.decode("utf-8"),
    ) -> Union[T, str]:
        """Get data from the byte-range ``begin`` to ``end`` and convert it with ``d_type``.

        :param begin: beginning of the data range
        :param end: end of the data range
        :param d_type: A function that takes a bytestring and converts
                       it to some type ``T``, defaults to decoding as `utf-8` string.

        """
        return d_type(self._line[(begin - 1) : end].strip())
