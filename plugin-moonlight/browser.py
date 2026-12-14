"""Moonlight launcher for OpenATV."""

import os
import re

from Components.ActionMap import ActionMap
from Components.Label import Label
from Components.Sources.List import List
from Screens.MessageBox import MessageBox
from Screens.Screen import Screen
from Screens.VirtualKeyBoard import VirtualKeyboard
from enigma import addInputDevice, removeInputDevice
from twisted.internet.threads import deferToThread

from . import _, network, servers, skin_xml
from .client import Client, helper_path
from .screens import GamepadTest, Library, MoonlightSummary, StreamBar
from .servers import Server
from .settings import MoonlightServerEditor

KEYS = os.environ.get("ENIGMA2_MOONLIGHT_KEYS", "/etc/enigma2/moonlight")


class Moonlight(Screen):
    skin = skin_xml("hosts")

    def __init__(self, session):
        Screen.__init__(self, session)
        self.setTitle("Moonlight")

        self["pcs"] = List(indexNames={"name": 0, "address": 1, "profile": 2, "state": 3})
        self["status"] = Label()
        self["key_info"] = Label(_("Test gamepad"))
        self["key_ok"] = Label()
        self["key_red"] = Label(_("Edit"))
        self["key_green"] = Label(_("Add PC"))
        self["key_yellow"] = Label(_("Search"))
        self["key_blue"] = Label(_("Pair"))

        self["actions"] = ActionMap(["OkCancelActions", "ColorActions", "DirectionActions", "InfoActions"], {
            "info": lambda: self.start("gamepad"),
            "ok": self.ok,
            "cancel": self.cancel,
            "red": self.red,
            "green": self.green,
            "yellow": self.yellow,
            "blue": self.blue,
            "up": lambda: self.move(-1),
            "down": lambda: self.move(1),
        }, -1)

        self.generation = 0
        self.statuses = {}
        self.saved = set()

        self.client = None
        self.playing = None
        self.bar = None
        self.keyboard = None
        self.monitor = None
        self.previous = None
        self.pad_node = None

        self.onClose.append(self.cleanup)
        self.onLayoutFinish.append(self.load)

    @property
    def current_pc(self):
        return self.servers[self["pcs"].getCurrentIndex()]

    def load(self):
        self["pcs"].enableAutoNavigation(False)
        try:
            self.servers = servers.load(KEYS)
            self.saved = {pc.address for pc in self.servers}
        except (OSError, ValueError, TypeError):
            self.servers = None
            self.describe()
            return

        self.refresh(0)
        self.search()

    def search(self):
        if self.client or self.servers is None:
            return

        self.generation += 1
        self["status"].setText(_("Searching for Sunshine PCs…"))
        for pc in self.servers:
            self.probe(pc.address)
        deferToThread(network.discover).addCallback(self.found, self.generation)

    def search_active(self, generation):
        # A worker can finish after a new search or after Enigma2 clears the screen.
        return getattr(self, "generation", None) == generation and not self.client

    def found(self, addresses, generation):
        if not self.search_active(generation):
            return

        known = {pc.address for pc in self.servers}
        for address in addresses or ():
            if address not in known:
                self.probe(address)
        self.describe()

    def probe(self, address):
        keys = KEYS if address in self.saved else None
        deferToThread(network.probe, address, keys).addCallback(self.checked, address, self.generation)

    def resume_probes(self, edited=None):
        # Opening a dialog invalidates outstanding status checks.
        for pc in self.servers or ():
            if pc == edited or pc.address not in self.statuses:
                self.probe(pc.address)

    def checked(self, result, address, generation):
        if not self.search_active(generation):
            return

        if not any(pc.address == address for pc in self.servers):
            if not result:
                return
            self.servers.append(Server(address, name=result[0]))

        self.statuses[address] = result
        self.refresh(self["pcs"].getCurrentIndex())

    def row(self, pc):
        status = self.statuses.get(pc.address)
        name = pc.name or (status and status[0])

        if pc.address not in self.statuses:
            state = "…"
        elif not status:
            state = _("Offline")
        elif status[1]:
            state = _("Online · paired")
        else:
            state = _("Online · pair")

        profile = f"{pc.codec_name} · {pc.height}p · {pc.fps} fps · {pc.bitrate} Mbit/s"
        return name or pc.address, pc.address if name else "", profile, state

    def refresh(self, index):
        rows = [self.row(pc) for pc in self.servers]
        self["pcs"].setList(rows or [("+   " + _("Add PC"), "", "", "")])
        self["pcs"].setCurrentIndex(min(index, max(0, len(rows) - 1)))
        if self.session.current_dialog is self:
            self.describe()

    def move(self, delta):
        if not self.client and self.servers:
            self["pcs"].setCurrentIndex((self["pcs"].getCurrentIndex() + delta) % len(self.servers))
            self.describe()

    def describe(self):
        if self.servers is None:
            self["status"].setText(_("Cannot read servers.json. Check the file before editing."))
            return
        if not self.servers:
            self["key_ok"].setText(_("Add PC"))
            self["status"].setText(_("Press OK to add a PC or YELLOW to search the network."))
            return

        self["key_ok"].setText(_("Show apps"))
        status = self.statuses.get(self.current_pc.address)
        self["status"].setText(_("Press BLUE to pair for the first time.") if status and not status[1] else "")

    def edit(self, new=False):
        if self.client or self.servers is None:
            return

        self.generation += 1
        index = len(self.servers) if new or not self.servers else self["pcs"].getCurrentIndex()
        pc = self.servers[index] if index < len(self.servers) else None
        others = [s.address for s in self.servers if s != pc]
        self.session.openWithCallback(lambda result=None: self.changed(index, result),
                                      MoonlightServerEditor, pc, others)

    def changed(self, index, result, probe=True):
        if result is True:  # ConfigListScreen.closeRecursive
            self.close()
            return
        if result is None:
            self.describe()
            self.resume_probes()
            return

        self.generation += 1
        previous = self.servers[index] if index < len(self.servers) else None
        updated = self.servers.copy()
        updated[index:index + 1] = [result] if result else []

        # Discovered PCs stay temporary until saved or paired.
        saved = self.saved.copy()
        if previous:
            saved.discard(previous.address)
        if result:
            saved.add(result.address)

        try:
            servers.save(KEYS, [pc for pc in updated if pc.address in saved])
        except (OSError, UnicodeError):
            self["status"].setText(_("Could not save the server list."))
            return

        if previous and (not result or result.address != previous.address):
            self.statuses.pop(previous.address, None)
        self.servers = updated
        self.saved = saved
        if probe:
            self.resume_probes(result)
        self.refresh(index)
        return True

    def createSummary(self):
        return MoonlightSummary

    def input_name(self):
        if self.mouse:
            return _("Mouse")
        return _("Gamepad") if self.pad_connected else _("No gamepad")

    def update_display(self):
        if self.bar and self.bar.shown:
            self.bar.update_values(self)
        for summary in self.summaries:
            summary.refresh()

    def ok(self):
        if self.playing:
            if self.bar.shown:
                self.bar.hide()
            else:
                self.bar.display(self)
        else:
            self.start("apps")

    def red(self):
        if self.playing:
            self.client.stop()
        else:
            self.edit()

    def green(self):
        if self.playing:
            if self.playing.gamepad:
                self.client.write("MOUSE")
        elif self.monitor:
            self.client.write("VIBRATE")
        else:
            self.edit(new=True)

    def yellow(self):
        if self.playing:
            self.client.write("ENTER")
        else:
            self.search()

    def blue(self):
        if not self.playing:
            self.start("pair")
            return

        self.bar.hide()
        self.keyboard = self.session.openWithCallback(self.send_text, VirtualKeyboard,
                                                      title=_("Send text to PC"), maxSize=256)

    def send_text(self, text):
        self.keyboard = None
        if self.playing and text:
            self.client.send_text(text)
        if not self.playing:
            self.show()

    def start(self, mode):
        if self.client:
            return
        if mode in ("apps", "pair") and not self.servers:
            self.edit()
            return

        binary = helper_path()
        if not binary:
            self["status"].setText(_("Moonlight helper missing for this CPU. In Docker, run make dev."))
            return

        self.generation += 1
        self.pad_connected = self.mouse = False
        self.actual_codec = None

        if mode == "gamepad":
            self.monitor = self.session.instantiateDialog(GamepadTest)
            self.hide()
            self.monitor.show()
            args = []
        else:
            self["status"].setText(_("Connecting to Sunshine…"))
            pc = self.current_pc
            args = [pc.address, KEYS]
            if mode == "quit":
                args.append(str(self.running_id))
            elif mode == "stream":
                args.extend(pc.options(self.selected_id))
                # Release the DVB decoders before the helper opens its sinks.
                self.previous = self.session.nav.getCurrentlyPlayingServiceOrGroup()
                self.session.nav.stopService()

        self.client = Client(mode, self.handle_event, self.finished)
        self.client.execute(binary, args)

    def choose_app(self):
        pc = self.current_pc
        if self.running_id and self.running_id not in self.apps:
            self.apps[self.running_id] = _("Active session")
        if not self.apps:
            self["status"].setText(_("No apps available on this PC."))
            return

        name = pc.name or (self.statuses.get(pc.address) or ("", False))[0]
        self.statuses[pc.address] = (name, True)
        self.refresh(self["pcs"].getCurrentIndex())
        self.session.openWithCallback(self.launch, Library, pc, self.apps, self.running_id, KEYS)

    def launch(self, app_id=None):
        if app_id is None:
            return

        self.selected_id = app_id
        if self.running_id and self.selected_id != self.running_id:
            message = _("Quit %s on the PC? Unsaved progress may be lost.") % self.apps[self.running_id]
            self.session.openWithCallback(self.confirm_quit, MessageBox, message,
                                          type=MessageBox.TYPE_YESNO, default=False)
        else:
            self.start("stream")

    def confirm_quit(self, confirmed):
        if confirmed:
            self.start("quit")
        else:
            self.choose_app()

    def handle_event(self, kind, value):
        if kind == "CODEC":
            self.actual_codec = value
        elif kind == "VIDEO":
            self.playing = self.current_pc
            self.app_title = self.apps[self.selected_id]
            self.stats = (-1, -1, -1, -1, -1)

            self.bar = self.session.instantiateDialog(StreamBar)
            self.bar.hide()
            self.update_display()
            self.hide()
        elif kind == "STATS" and self.playing:
            self.stats = tuple(map(int, value.split()))
            self.update_display()
        elif kind == "MOUSE" and self.playing:
            self.mouse = value == "1"
            self.bar.display(self, 2000)
            self.update_display()
        elif kind == "PIN":
            self["status"].setText(_("Enter PIN %s in Sunshine on your PC.") % value)
        else:
            self.handle_gamepad(kind, value)

    def handle_gamepad(self, kind, value):
        if kind == "RUMBLE" and self.monitor:
            self.monitor.enable_vibration()
        elif kind == "STATE" and self.monitor:
            self.monitor.update_state(*value.split())
        elif kind == "PADNODE" and re.fullmatch(r"/dev/input/event[0-9]+", value):
            # Only release devices that the helper has identified as gamepads.
            self.pad_node = value
            removeInputDevice(value)
        elif kind == "PAD":
            self.pad_connected = value != "OFF"
            if not self.pad_connected:
                self.restore_pad()

            if self.monitor:
                if self.pad_connected:
                    self.monitor.connected(value)
                else:
                    self.monitor.disconnected()

    def restore_pad(self):
        if self.pad_node and os.path.exists(self.pad_node):
            addInputDevice(self.pad_node)
        self.pad_node = None

    def restore(self):
        nav = self.session.nav
        if self.previous is not None and nav.getCurrentlyPlayingServiceOrGroup() is None:
            nav.playService(self.previous)
        self.previous = None

    def cleanup(self):
        if self.client:
            self.client.close()
            self.client = None
        self.restore_pad()

        if self.bar is not None:
            self.session.deleteDialog(self.bar)
            self.bar = None
            self.playing = None
            self.update_display()
        if self.keyboard is not None and self.session.current_dialog is self.keyboard:
            self.keyboard.close(None)
        if self.monitor:
            self.session.deleteDialog(self.monitor)
            self.monitor = None

        self.restore()

    def finished(self, code):
        client = self.client
        self.cleanup()
        self.show()

        if client.stopping:
            self.describe()
            self.resume_probes()
            if client.mode == "stream" and self.actual_codec:
                self["status"].setText(_("Disconnected. Last video codec: %s") % self.actual_codec)
        elif code:
            self["status"].setText(client.error or _("Moonlight could not start."))
        elif client.mode == "apps":
            self.apps = client.apps
            self.running_id = client.running_id
            self.choose_app()
        elif client.mode == "pair":
            index = self["pcs"].getCurrentIndex()
            pc = self.current_pc
            if pc.address in self.saved or self.changed(index, pc, probe=False):
                self.start("apps")
        elif client.mode == "quit":
            self.start("stream" if self.selected_id else "apps")
        else:
            self["status"].setText(_("Video ended."))

    def cancel(self):
        if not self.client:
            self.close()
        elif self.bar and self.bar.shown:
            self.bar.hide()
        else:
            self.client.stop()
