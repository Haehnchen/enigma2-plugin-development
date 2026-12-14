"""Saved Sunshine hosts and their streaming settings."""

import json
from dataclasses import asdict, dataclass
from ipaddress import IPv4Address
from pathlib import Path
from tempfile import NamedTemporaryFile

HEIGHTS = (720, 1080)
RATES = (30, 60)
BITRATES = (3, 5, 8, 10, 15, 20, 30, 40)


@dataclass(frozen=True)
class Server:
    address: str
    name: str = ""
    app: str = "Desktop"
    height: int = 720
    fps: int = 60
    bitrate: int = 5
    gamepad: bool = True
    codec: str = "h264"

    def __post_init__(self):
        if not isinstance(self.address, str):
            raise ValueError("Invalid host")
        ip = IPv4Address(self.address)
        if ip.is_unspecified or ip.is_multicast or ip.is_reserved:
            raise ValueError("Invalid host")

        for value, choices in ((self.height, HEIGHTS), (self.fps, RATES), (self.bitrate, BITRATES)):
            if not isinstance(value, int) or value not in choices:
                raise ValueError("Invalid video settings")
        if self.codec not in ("h264", "h265") or not isinstance(self.gamepad, bool):
            raise ValueError("Invalid streaming settings")

        if not self.app:
            raise ValueError("Missing app name")
        for label in (self.name, self.app):
            if not isinstance(label, str) or any(ord(c) < 32 for c in label):
                raise ValueError("Invalid label")

    @property
    def codec_name(self):
        return "H.265" if self.codec == "h265" else "H.264"

    def options(self, app_id):
        return [
            str(app_id), str(self.height), str(self.fps), str(self.bitrate * 1000),
            str(int(self.gamepad)), self.codec,
        ]


def load(directory):
    path = Path(directory) / "servers.json"
    try:
        entries = json.loads(path.read_text(encoding="utf-8"))
    except FileNotFoundError:
        return []

    if not isinstance(entries, list) or not all(isinstance(item, dict) for item in entries):
        raise ValueError("Invalid server list")
    servers = [Server(**item) for item in entries]
    if len({pc.address for pc in servers}) != len(servers):
        raise ValueError("Duplicate host")
    return servers


def save(directory, servers):
    folder = Path(directory)
    folder.mkdir(mode=0o700, parents=True, exist_ok=True)
    data = json.dumps([asdict(pc) for pc in servers], ensure_ascii=False, indent=2)

    # Replace the list only after the entire file has been written.
    temp = NamedTemporaryFile("w", dir=folder, delete=False, encoding="utf-8")
    try:
        with temp:
            temp.write(data)
        Path(temp.name).replace(folder / "servers.json")
    except (OSError, UnicodeError):
        Path(temp.name).unlink(missing_ok=True)
        raise
