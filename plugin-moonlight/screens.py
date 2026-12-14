"""Remote control library, stream overlay and front-panel display."""

from collections import OrderedDict

from Components.ActionMap import ActionMap
from Components.Label import Label
from Components.Pixmap import Pixmap
from Components.Sources.List import List
from Screens.Screen import Screen
from enigma import ePicLoad, eTimer
from twisted.internet.defer import Deferred, DeferredSemaphore, inlineCallbacks
from twisted.internet.threads import deferToThread

from . import _, network, skin_xml


COLUMNS = 4
cover_slots = DeferredSemaphore(2)


class GamepadTest(Screen):
    skin = skin_xml("gamepad")
    BUTTONS = ("↑", "↓", "←", "→", "Start", "Back", "L3", "R3",
               "LB", "RB", "Guide", "", "A", "B", "X", "Y")

    def __init__(self, session):
        super().__init__(session)
        self.skinName = "MoonlightGamepadTest"
        self.setTitle(_("Gamepad test"))

        for key in ("status", "buttons", "triggers", "sticks", "key_green"):
            self[key] = Label()
        self["icon_green"] = Pixmap()
        self["key_exit"] = Label(_("Back"))
        self.disconnected()

    def disconnected(self):
        self["status"].setText(_("Waiting for gamepad…"))
        self["icon_green"].hide()
        for key in ("buttons", "triggers", "sticks", "key_green"):
            self[key].setText("")

    def connected(self, device):
        self["status"].setText(_("Gamepad connected (%s)") % device)

    def enable_vibration(self):
        self["icon_green"].show()
        self["key_green"].setText(_("Test vibration"))

    def update_state(self, flags, lt, rt, lx, ly, rx, ry):
        mask = int(flags, 16)
        buttons = "  ".join(name for i, name in enumerate(self.BUTTONS) if mask & (1 << i))
        self["buttons"].setText(buttons or "–")
        self["triggers"].setText(f"LT   {lt}          RT   {rt}")
        self["sticks"].setText(f"L   ({lx}, {ly})          R   ({rx}, {ry})")


class Library(Screen):
    skin = skin_xml("library")

    def __init__(self, session, pc, apps, running, keys):
        Screen.__init__(self, session)
        self.pc = pc
        self.key_directory = keys
        self.running = running
        self.generation = 0
        self.covers = OrderedDict()

        self.entries = list(reversed(apps.items()))
        self.index = next((i for i, (key, name) in enumerate(self.entries)
                           if key == running or (not running and name == pc.app)), 0)

        self.skinName = "MoonlightLibrary"
        self.setTitle(_("Moonlight · Apps on %s (%d)") % (pc.name or pc.address, len(self.entries)))
        self["apps"] = List(indexNames={"initial": 0, "title": 1, "art": 2})
        self["key_ok"] = Label()
        if running:
            self["key_red"] = Label(_("Quit active app"))
        self["key_exit"] = Label(_("Back"))

        self["actions"] = ActionMap(["OkCancelActions", "ColorActions", "DirectionActions"], {
            "ok": lambda: self.close(self.entries[self.index][0]),
            "cancel": self.close,
            "red": self.quit_app,
            "left": lambda: self.move(-1),
            "right": lambda: self.move(1),
            "up": lambda: self.move(-COLUMNS),
            "down": lambda: self.move(COLUMNS),
        }, -2)
        self.onLayoutFinish.append(self.render_page)

    def createSummary(self):
        return MoonlightSummary

    def quit_app(self):
        if self.running:
            self.close(0)

    def move(self, step):
        old = self.index
        if abs(step) == 1:
            self.index = (old + step) % len(self.entries)
        else:
            self.index = max(0, min(len(self.entries) - 1, old + step))

        if old // COLUMNS != self.index // COLUMNS:
            self.render_page()
        else:
            self.focus_tile()

    def focus_tile(self):
        self["apps"].index = self.index % COLUMNS
        selected = self.entries[self.index][0]
        self["key_ok"].setText(_("Resume") if selected == self.running else _("Start"))

    def render_page(self):
        self.generation += 1
        start = self.index // COLUMNS * COLUMNS
        page = self.entries[start:start + COLUMNS]

        self["apps"].enableAutoNavigation(False)
        self["apps"].list = [
            ("" if key in self.covers else name[:1].upper(), name, self.covers.get(key))
            for key, name in page
        ]
        self.focus_tile()

        for i, (key, _) in enumerate(page):
            if key in self.covers:
                self.covers.move_to_end(key)
            else:
                cover_slots.run(self.load_cover, key, i, self.generation)

    @inlineCallbacks
    def load_cover(self, key, i, generation):
        if getattr(self, "generation", None) != generation:
            return

        try:
            image = yield deferToThread(network.cover, self.pc.address, key, self.key_directory)
        except (OSError, ValueError, network.HTTPException):
            return

        # ePicLoad opens the file asynchronously. Keep it until PictureData fires.
        with image:
            if getattr(self, "generation", None) != generation:
                return

            decoder = ePicLoad()
            decoder.setPara((180, 240, 1, 1, False, 1, "#0013243c"))
            ready = Deferred()
            decoder.PictureData.get().append(ready.callback)
            try:
                if decoder.startDecode(image.name):
                    return
                yield ready
                art = decoder.getData()
            finally:
                decoder.PictureData.get().clear()

        if art is None or getattr(self, "generation", None) != generation:
            return

        self.covers[key] = art
        if len(self.covers) > 16:
            self.covers.popitem(last=False)
        grid = self["apps"]
        grid.updateEntry(i, ("", grid.list[i][1], art))


def metrics(values):
    fps, kbps, ping, host, delay = values
    return (
        f"{fps} FPS" if fps >= 0 else "– FPS",
        f"{kbps / 1000:.1f} Mbit/s" if kbps >= 0 else "– Mbit/s",
        f"{ping} ms" if ping >= 0 else "–",
        f"{host / 10:.1f} ms" if host >= 0 else "–",
        f"{delay} ms" if delay >= 0 else "–",
    )


class StreamBar(Screen):
    skin = skin_xml("stream-bar")

    def __init__(self, session):
        Screen.__init__(self, session)
        self.skinName = "MoonlightStreamBar"
        for key in ("app", "mode", "video", "latency", "key_green"):
            self[key] = Label()
        self["icon_green"] = Pixmap()
        self["key_red"] = Label(_("Disconnect"))
        self["key_yellow"] = Label(_("Enter"))
        self["key_blue"] = Label(_("Keyboard"))

        self.timer = eTimer()
        self.timer.callback.append(self.hide)
        self.onHide.append(self.timer.stop)

    def display(self, player, timeout=5000):
        self.update_values(player)
        self.show()
        self.timer.start(timeout, True)

    def update_values(self, player):
        pc = player.playing
        fps, rate, ping, host, delay = metrics(player.stats)

        self["app"].setText(f"{pc.address} {player.app_title}")
        self["mode"].setText(player.input_name())
        self["video"].setText(f"{pc.height}p   {player.actual_codec}   {fps}   {rate}")
        self["latency"].setText(_("Network RTT  %s      Host  %s      Decoder offset  %s") % (ping, host, delay))

        action = _("Gamepad") if player.mouse else _("Mouse mode")
        self["icon_green"].setVisible(pc.gamepad)
        self["key_green"].setText(action if pc.gamepad else "")


class MoonlightSummary(Screen):
    skin = skin_xml("player-summary")
    live_fields = ("app", "video", "delay", "network", "rate", "mode")

    def __init__(self, session, parent):
        super().__init__(session, parent)
        self["brand"] = Label("Moonlight")
        self["divider"] = Label()
        for field in self.live_fields:
            self[field] = Label()
        self.onShow.append(self.refresh)

    def refresh(self):
        player = self.parent
        pc = getattr(player, "playing", None)
        self["brand"].setVisible(pc is None)
        self["divider"].setVisible(pc is not None)
        if pc is None:
            for field in self.live_fields:
                self[field].setText("")
            return

        fps, rate, ping, _host, delay = metrics(player.stats)
        self["app"].setText(player.app_title)
        self["video"].setText(f"{pc.height}p   ·   {player.actual_codec}   ·   {fps}")
        self["delay"].setText(_("Decoder offset  %s") % delay)
        self["network"].setText(f"RTT  {ping}")
        self["rate"].setText(rate)
        self["mode"].setText(player.input_name())
