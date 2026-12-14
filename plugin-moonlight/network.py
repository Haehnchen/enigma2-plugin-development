"""Blocking LAN requests. Call only from the worker pool."""

import ssl
import subprocess
from http.client import HTTPConnection, HTTPSConnection, HTTPException
from ipaddress import IPv4Address
from pathlib import Path
from struct import unpack_from
from tempfile import NamedTemporaryFile
from urllib.parse import urlencode
from xml.etree import ElementTree


def discover():
    """Resolve the default Sunshine service on LAN interfaces."""
    try:
        scan = subprocess.run(["avahi-browse", "-prt", "_nvstream._tcp"],
                              capture_output=True, timeout=5, check=True)
    except (OSError, subprocess.SubprocessError):
        return None

    addresses = set()
    for line in scan.stdout.decode("utf-8", "replace").splitlines():
        fields = line.split(";")
        if len(fields) < 9 or fields[0] != "=" or fields[8] != "47989":
            continue

        try:
            ip = IPv4Address(fields[7])
        except ValueError:
            continue
        if not (ip.is_loopback or ip.is_unspecified or ip.is_multicast or ip.is_reserved):
            addresses.add(str(ip))
    return sorted(addresses)[:24]


def request(address, path, limit, keys=None, **params):
    if keys:
        # Match the native client's handling of self-signed Sunshine hosts.
        directory = Path(keys)
        context = ssl.SSLContext(ssl.PROTOCOL_TLS_CLIENT)
        context.check_hostname = False
        context.verify_mode = ssl.CERT_NONE
        context.load_cert_chain(directory / "client.pem", directory / "key.pem")

        params["uniqueid"] = (directory / "uniqueid.dat").read_text().strip()
        conn = HTTPSConnection(address, 47984, timeout=3, context=context)
    else:
        conn = HTTPConnection(address, 47989, timeout=2)

    try:
        conn.request("GET", "/" + path + "?" + urlencode(params))
        response = conn.getresponse()
        data = response.read(limit + 1)
        if response.status != 200 or len(data) > limit:
            raise ValueError("Invalid Sunshine response")
        return data
    finally:
        conn.close()


def probe(address, keys):
    try:
        info = ElementTree.fromstring(request(address, "serverinfo", 65536))
        name = " ".join(info.findtext("hostname", "").split())[:64]
        if not info.findtext("appversion"):
            return None
    except (OSError, HTTPException, ValueError, ElementTree.ParseError):
        return None

    # Only the authenticated endpoint reports pairing for this client.
    paired = False
    if keys and (Path(keys) / "client.pem").exists():
        try:
            secure = ElementTree.fromstring(request(address, "serverinfo", 65536, keys))
            paired = secure.findtext("PairStatus") == "1"
        except (OSError, HTTPException, ValueError, ElementTree.ParseError):
            pass
    return name, paired


def cover_size(data):
    """Bound decoded memory before handing a PNG or JPEG to ePicLoad."""
    if len(data) >= 24 and data.startswith(b"\x89PNG\r\n\x1a\n\x00\x00\x00\rIHDR"):
        return unpack_from(">II", data, 16)

    if data.startswith(b"\xff\xd8"):
        # Skip metadata segments to the JPEG frame header.
        pos = 2
        while pos + 9 <= len(data) and data[pos] == 0xff:
            marker = data[pos + 1]
            if marker == 0xff:
                pos += 1
                continue

            length, = unpack_from(">H", data, pos + 2)
            if length < 2 or pos + 2 + length > len(data) or marker in (0xd9, 0xda):
                break
            if marker in (0xc0, 0xc1, 0xc2) and length >= 8:
                height, width = unpack_from(">HH", data, pos + 5)
                return width, height
            pos += 2 + length
    raise ValueError("Invalid cover")


def cover(address, app_id, keys):
    data = request(address, "appasset", 4 * 1024 * 1024, keys,
                   appid=app_id, AssetType=2, AssetIdx=0)
    width, height = cover_size(data)
    if not 0 < width * height <= 8_000_000:
        raise ValueError("Invalid cover dimensions")

    image = NamedTemporaryFile(prefix="moonlight-cover-")
    try:
        image.write(data)
        image.flush()
        return image
    except OSError:
        image.close()
        raise
