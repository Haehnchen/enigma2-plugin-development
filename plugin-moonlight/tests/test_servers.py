import json
import unittest
from pathlib import Path
from tempfile import TemporaryDirectory
from unittest.mock import patch

from servers import Server, load, save


class ServerListTest(unittest.TestCase):
    def setUp(self):
        folder = TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.directory = Path(folder.name)
        self.path = self.directory / "servers.json"

    def test_round_trip(self):
        self.assertEqual(load(self.directory), [])
        pcs = [Server("192.0.2.1", name="Büro", codec="h265"), Server("192.0.2.2")]
        save(self.directory, pcs)
        self.assertEqual(load(self.directory), pcs)

    def test_invalid_profiles(self):
        for field, value in (("address", 1234), ("height", 720.0), ("fps", 60.0),
                             ("bitrate", 5.0), ("name", "a\nb"), ("app", "")):
            with self.subTest(field=field):
                entry = {"address": "192.0.2.1", field: value}
                self.path.write_text(json.dumps([entry]))
                with self.assertRaises(ValueError):
                    load(self.directory)

    def test_duplicate_address(self):
        entry = {"address": "192.0.2.1"}
        self.path.write_text(json.dumps([entry, entry]))
        with self.assertRaises(ValueError):
            load(self.directory)

    def test_failed_replace_preserves_list_and_removes_temp_file(self):
        pcs = [Server("192.0.2.1")]
        save(self.directory, pcs)

        with patch.object(Path, "replace", side_effect=OSError), self.assertRaises(OSError):
            save(self.directory, [])

        self.assertEqual(load(self.directory), pcs)
        self.assertEqual(list(self.directory.iterdir()), [self.path])
