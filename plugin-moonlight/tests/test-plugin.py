"""Launch the plugin and check the actual X11 video plane, lifecycle and errors."""

from os import environ
from pathlib import Path
from subprocess import check_output
from traceback import print_exc
from unittest.mock import patch

from enigma import eTimer, quitMainloop
from Plugins.Plugin import PluginDescriptor
from Plugins.Extensions.MoonlightClient import catalog, network, servers
from Plugins.Extensions.MoonlightClient.browser import KEYS, Moonlight
from Plugins.Extensions.MoonlightClient.client import Client
from Plugins.Extensions.MoonlightClient.screens import Library, MoonlightSummary
from Plugins.Extensions.MoonlightClient.settings import MoonlightServerEditor
from Screens.VirtualKeyBoard import VirtualKeyboard
from Screens.MessageBox import MessageBox
from Screens.PluginBrowser import PluginBrowser


class Test:
    def __init__(self, session):
        self.session = session
        self.live = "TEST_KEYS" in environ
        self.host = environ.get("TEST_HOST", "127.0.0.1")

        self.timer = eTimer()
        self.timer.callback.append(self.advance)
        self.steps = self.run()
        self.timer.start(500, True)

    def advance(self):
        try:
            self.timer.start(next(self.steps), True)
        except StopIteration:
            print("[MoonlightTest] PASS", flush=True)
            quitMainloop(0)
        except Exception:
            print_exc()
            quitMainloop(1)

    def run(self):
        assert catalog("en_US").gettext("Show apps") == "Show apps"
        assert catalog("fr_FR").gettext("Show apps") == "Show apps"
        assert catalog("de_DE").gettext("Show apps") == "Apps anzeigen"
        assert catalog("de_AT").gettext("Moonlight · Edit PC") == "Moonlight · PC bearbeiten"

        browser = self.session.open(PluginBrowser)
        yield 300
        index = next(i for i, row in enumerate(browser.pluginList)
                     if row[1] == "Moonlight" and row[0].key == "MoonlightClient")
        browser.currentList.setCurrentIndex(index)
        browser.keySelect()
        yield 300

        screen = self.session.current_dialog
        assert isinstance(screen, Moonlight)
        assert "key_menu" not in screen
        summary = self.session.summary
        assert isinstance(summary, MoonlightSummary)
        assert summary["brand"].visible and not summary["divider"].visible
        assert summary["brand"].getText() == "Moonlight"

        yield from self.check_gamepad(screen)
        yield from self.check_editor(screen)
        yield from self.check_playback(screen)

        screen.cancel()
        yield 300
        assert self.session.current_dialog is browser

    def check_gamepad(self, screen):
        nav = self.session.nav
        before = nav.getCurrentlyPlayingServiceReference()
        screen.start("gamepad")
        yield 400
        assert screen.client and screen.monitor.shown and not screen.shown

        screen.client.feed(b"PAD USB\nSTATE 1001 64 0 -12")
        screen.client.feed(b"34 123 0 0\n")
        assert "USB" in screen.monitor["status"].getText()
        assert "↑  A" in screen.monitor["buttons"].getText() and "-1234" in screen.monitor["sticks"].getText()

        screen.client.feed(b"RUMBLE\n")
        assert screen.monitor["icon_green"].visible
        screen.client.feed(b"PAD OFF\n")
        assert "USB" not in screen.monitor["status"].getText()
        assert not screen.monitor["icon_green"].visible

        screen.cancel()
        yield 300
        assert screen.client is None
        assert nav.getCurrentlyPlayingServiceReference() == before

    def check_editor(self, screen):
        screen.edit(new=True)
        yield 300
        editor = self.session.current_dialog
        assert isinstance(editor, MoonlightServerEditor)
        assert "Setup" in editor.skinName and "fullUIActions" in editor
        assert editor["description"].getText() == editor.getCurrentDescription()
        assert all(item[2] for item in editor["config"].list)

        editor.keyDown()
        assert editor.getCurrentItem() is editor.pc_name
        assert editor["description"].getText() == editor.getCurrentDescription()

        editor.ip.value = [int(n) for n in self.host.split(".")]
        editor.pc_name.value = "Test PC"
        assert editor.gamepad.value and editor.codec.value == "h264"
        assert not any(hasattr(editor, field) for field in ("audio", "app", "playback"))
        assert editor.fps.value == "60"
        if self.live:
            editor.codec.value = environ.get("TEST_CODEC", "h265")
        editor.keySave()
        yield 300
        assert servers.load(KEYS)[0].address == self.host

        screen.statuses.clear()
        previous_search = screen.generation
        screen.edit()
        yield 250
        editor = self.session.current_dialog
        assert editor["key_yellow"].getText() == "Remove"
        editor.pc_name.value = "Discard this change"
        editor.keyCancel()
        yield 250
        assert isinstance(self.session.current_dialog, MessageBox)
        with patch.object(screen, "probe") as probe:
            self.session.current_dialog.close(True)
            yield 350
            probe.assert_called_once_with(self.host)

        assert self.session.current_dialog is screen
        assert servers.load(KEYS)[0].name == "Test PC"

        # Ignore results from the search that started before the edit.
        screen.checked(("Stale", False), "192.0.2.52", previous_search)
        assert len(screen.servers) == 1

        screen.checked(("Sunshine", False), "192.0.2.52", screen.generation)
        screen.checked(("Sunshine", False), "192.0.2.52", screen.generation)
        assert len(screen.servers) == 2 and len(servers.load(KEYS)) == 1

        screen.changed(1, servers.Server("192.0.2.52", height=1080, fps=30, bitrate=10, gamepad=False))
        screen.move(0)
        assert screen.servers[1].options(42) == ["42", "1080", "30", "10000", "0", "h264"]
        assert screen["pcs"].list[1][2] == "H.264 · 1080p · 30 fps · 10 Mbit/s"
        screen.move(-1)
        assert screen["pcs"].getCurrent()[2] == f"{screen.servers[0].codec_name} · 720p · 60 fps · 5 Mbit/s"

        screen.changed(1, False)
        assert len(servers.load(KEYS)) == 1

    def check_playback(self, screen):
        nav = self.session.nav
        before = nav.getCurrentlyPlayingServiceReference()

        if self.live:
            screen.start("apps")
            yield 1500
            assert isinstance(self.session.current_dialog, Library), screen["status"].getText()
            library = self.session.current_dialog
            assert library.entries[library.index][1] == "Desktop"
            assert library["apps"].list[0][2] is not None
            library.close(library.entries[library.index][0])
        else:
            yield from self.check_library(screen)

        yield 3700
        assert screen.client and not screen.shown, screen["status"].getText()
        assert nav.getCurrentlyPlayingServiceReference() is None
        assert screen.actual_codec == (screen.servers[0].codec_name if self.live else "H.264")

        yield from self.check_video()

        if self.live:
            yield from self.check_controls(screen)
        else:
            screen.ok()
            screen.client.feed(b"STATS 60 4950 1 25 38\n")
            assert screen.bar["app"].getText() == f"{self.host} Städte"
            assert screen.bar["video"].getText() == "720p   H.264   60 FPS   5.0 Mbit/s"
            screen.cancel()  # Hide the bar.
            screen.cancel()  # End playback.

        yield 650
        assert screen.shown and screen.client is None
        assert self.session.summary["brand"].visible
        assert not self.session.summary["delay"].getText()
        assert nav.getCurrentlyPlayingServiceReference() == before

        if not self.live:
            screen.client = Client("apps", screen.handle_event, screen.finished)
            screen.client.expired()
            assert screen.client is None and screen["status"].getText() == "Connection timed out."

            screen.start("apps")
            yield 1800
            assert screen.shown and not screen.client, screen["status"].getText()
            assert "Cannot reach Sunshine" in screen["status"].getText(), screen["status"].getText()
            assert nav.getCurrentlyPlayingServiceReference() == before

    def check_library(self, screen):
        nav = self.session.nav
        before = nav.getCurrentlyPlayingServiceReference()

        screen.client = Client("apps", screen.handle_event, screen.finished)
        screen.client.feed(b"RUNNING 7\nAPP 7 U3TD")
        screen.client.feed(b"pGR0ZQ==\nAPP 8 RGVza3RvcA==\n")
        assert screen.client.apps == {7: "Städte", 8: "Desktop"}
        screen.client.apps.update({9: "Steam Big Picture", 10: "Low Res Desktop", 11: "Arcade"})

        # Use real PNG/JPEG decoders without a host. Reject oversized covers.
        icon = Path(network.__file__).with_name("plugin.png")
        png = icon.read_bytes()
        jpeg = check_output(["convert", str(icon), "jpeg:-"])
        oversized = png[:16] + (4096).to_bytes(4, "big") * 2 + png[24:]
        request = network.request

        def preview(address, path, limit, keys=None, **params):
            if path == "appasset":
                return {7: png, 8: jpeg, 9: oversized}.get(params["appid"], b"")
            return request(address, path, limit, keys, **params)

        with patch.object(network, "request", preview):
            screen.finished(0)
            yield 500
            dialog = self.session.current_dialog
            assert isinstance(dialog, Library)
            assert dialog.getTitle() == "Moonlight · Apps on Test PC (5)"
            assert self.session.summary["brand"].visible
            assert dialog.entries[dialog.index][0] == 7
            assert len(dialog["apps"].list) == 1 and dialog["apps"].index == 0
            assert dialog["apps"].list[0][2] is not None
            assert dialog["key_ok"].getText() == "Resume"
            dialog.move(-1)
            yield 500

        assert len(dialog["apps"].list) == 4 and dialog["apps"].index == 3
        assert dialog["apps"].list[3][2] is not None
        assert dialog["apps"].list[2] == ("S", "Steam Big Picture", None)
        assert not list(Path("/tmp").glob("moonlight-cover-*"))
        assert dialog.entries[dialog.index] == (8, "Desktop")
        assert dialog["apps"].index == dialog.index and dialog["key_ok"].getText() == "Start"

        dialog.close(dialog.entries[dialog.index][0])
        yield 300
        assert isinstance(self.session.current_dialog, MessageBox)
        self.session.current_dialog.close(False)
        yield 300
        assert isinstance(self.session.current_dialog, Library)
        self.session.current_dialog.close()
        yield 300
        assert screen.client is None and nav.getCurrentlyPlayingServiceReference() == before

        screen.launch(7)

    def check_video(self):
        shots = []
        for i in range(2):
            name = "/tmp/moonlight-%s.png" % i
            check_output(["import", "-window", "root", name])
            pixels = check_output(["convert", name, "-depth", "8", "rgb:-"])
            assert len(pixels) == 1280 * 720 * 3
            if not self.live:
                assert all(abs(c - ref) < 10 for c, ref in zip(pixels[:3], (11, 23, 42)))
                assert max(pixels[3 * 240 * 1280:3 * 330 * 1280]) > 220
            shots.append(pixels)
            yield 1150

        if not self.live:
            assert shots[0] != shots[1], "The video did not advance"

    def check_controls(self, screen):
        assert screen.stats[0] > 0 and screen.stats[1] > 0
        assert not screen.bar.shown
        screen.ok()
        yield 300
        assert screen.bar.shown and "FPS" in screen.bar["video"].getText()
        assert screen.bar["app"].getText() == f"{self.host} Desktop"
        assert " / " not in screen.bar["video"].getText()

        summary = self.session.summary
        assert not summary["brand"].visible and summary["divider"].visible
        assert summary["app"].getText() == "Desktop"
        screen.client.feed(b"STATS 60 4950 1 25 38\n")
        assert summary["delay"].getText() == "Decoder offset  38 ms"
        assert summary["delay"].getText() in screen.bar["latency"].getText()
        screen.client.feed(b"STATS 60 5100 1 23 -1\n")
        assert summary["delay"].getText().endswith("–")
        screen.cancel()
        assert screen.client and not screen.bar.shown

        screen.green()
        yield 400
        assert screen.mouse and screen.bar.shown
        screen.green()
        yield 400
        assert not screen.mouse

        screen.blue()
        yield 400
        assert isinstance(self.session.current_dialog, VirtualKeyboard)
        self.session.current_dialog.close("Test äöü")
        yield 400
        assert not screen.shown and screen.client.process.running()

        screen.yellow()
        screen.red()


def start(reason, session=None, **kwargs):
    if reason == PluginDescriptor.REASON_START:
        session.moonlight_test = Test(session)


def Plugins(**kwargs):
    return PluginDescriptor(where=PluginDescriptor.WHERE_SESSIONSTART, fnc=start)
