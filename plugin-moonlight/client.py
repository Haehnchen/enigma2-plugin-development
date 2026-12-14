"""Run one native Moonlight command and frame its line-based output."""

import base64
import os

from enigma import eConsoleAppContainer, eTimer

from . import ROOT, _


def helper_path():
    target = {"armv7l": "armhf", "x86_64": "amd64"}.get(os.uname().machine)
    if target:
        path = ROOT / "bin" / f"moonlight-{target}"
        if os.access(path, os.X_OK):
            return str(path)


def error_message(line):
    if line.startswith("Cannot reach Sunshine"):
        return _("Cannot reach Sunshine.")
    if line.startswith("Moonlight connection ended ("):
        return _("Moonlight connection ended (%s)") % line.partition("(")[2].rstrip(")")
    if line.startswith(("Video pipeline:", "Video error:")):
        return _("Video error: %s") % line.partition(": ")[2][:100]
    return _(line[:120])


class Client:
    def __init__(self, mode, on_event, on_exit):
        self.mode = mode
        self.on_event = on_event
        self.on_exit = on_exit

        self.process = eConsoleAppContainer()
        self.process.dataAvail.append(self.feed)
        self.process.appClosed.append(on_exit)
        self.timer = eTimer()
        self.timer.callback.append(self.expired)

        self.stopping = False
        self.buffer = b""
        self.error = ""
        self.apps = {}
        self.running_id = 0

    def execute(self, binary, args):
        if self.mode != "gamepad":
            self.timer.start(90000 if self.mode == "pair" else 20000, True)
        if self.process.execute(binary, binary, self.mode, *args):
            self.on_exit(1)

    def write(self, command):
        if not self.stopping and self.process.running():
            self.process.write(command + "\n")

    def send_text(self, text):
        self.write("TEXT " + base64.b64encode(text.encode()).decode("ascii"))

    def feed(self, chunk):
        if self.stopping:
            return

        # A console read can split a line anywhere, even inside a UTF-8 character.
        *lines, self.buffer = (self.buffer + chunk).split(b"\n")
        for raw in lines:
            if raw:
                self.handle_line(raw.decode("utf-8", "replace"))

    def handle_line(self, line):
        kind, _, value = line.partition(" ")
        if self.mode == "apps" and kind == "RUNNING":
            self.running_id = int(value)
        elif self.mode == "apps" and kind == "APP":
            app_id, _, title = value.partition(" ")
            name = base64.b64decode(title).decode("utf-8", "replace")
            self.apps[int(app_id)] = " ".join(name.split()) or app_id
        elif kind in ("VIDEO", "CODEC", "STATS", "MOUSE", "PAD", "PADNODE", "STATE", "RUMBLE", "PIN"):
            if kind == "VIDEO":
                self.timer.stop()
            self.on_event(kind, value)
        else:
            self.error = error_message(line)

    def stop(self):
        if not self.stopping:
            self.stopping = True
            self.timer.start(1500, True)
            self.process.sendCtrlC()

    def expired(self):
        if not self.stopping:
            self.error = _("Connection timed out.")
        self.on_exit(1)

    def close(self):
        self.timer.stop()
        self.timer.callback.remove(self.expired)

        self.process.dataAvail.remove(self.feed)
        self.process.appClosed.remove(self.on_exit)
        if self.process.running():
            self.process.kill()
