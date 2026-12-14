"""Per-PC stream settings in the receiver's standard Setup screen."""

from Components.ActionMap import HelpableActionMap
from Components.ConfigList import ConfigListScreen
from Components.Label import Label
from Components.Sources.StaticText import StaticText
from Components.config import ConfigIP, ConfigSelection, ConfigText, ConfigYesNo, getConfigListEntry
from Screens.MessageBox import MessageBox
from Screens.Screen import Screen
from Screens.Setup import Setup

from . import _
from .servers import BITRATES, HEIGHTS, RATES, Server


class MoonlightServerEditor(Screen, ConfigListScreen):
    skin = Setup.skin
    createSummary = ConfigListScreen.createSummary

    def __init__(self, session, server, addresses):
        Screen.__init__(self, session, mandatoryWidgets=["config", "description", "footnote"], enableHelp=True)
        self.skinName = ["MoonlightServerEditor", "Setup"]
        self.setImage("Setup", "setup")
        self.setTitle(_("Moonlight · Edit PC") if server else _("Moonlight · Add PC"))

        self.addresses = addresses
        self.original = server
        self["description"] = Label()
        self["footnote"] = Label()
        if server:
            self["key_yellow"] = StaticText(_("Remove"))
            self["removeActions"] = HelpableActionMap(self, ["ColorActions"], {
                "yellow": (self.remove, _("Remove this PC from the list")),
            })

        def choices(values, default, suffix):
            return ConfigSelection([(str(n), f"{n}{suffix}") for n in values], default=str(default))

        current = server or Server("192.168.0.1")
        self.ip = ConfigIP(default=[int(n) for n in current.address.split(".")], auto_jump=True)
        self.pc_name = ConfigText(default=current.name, fixed_size=False)

        self.height = choices(HEIGHTS, current.height, "p")
        self.fps = choices(RATES, current.fps, " fps")
        self.bitrate = choices(BITRATES, current.bitrate, " Mbit/s")
        self.codec = ConfigSelection(choices=[
            ("h264", "H.264"),
            ("h265", _("Prefer H.265 (HEVC)")),
        ], default=current.codec)
        self.gamepad = ConfigYesNo(default=current.gamepad)

        ConfigListScreen.__init__(self, [
            getConfigListEntry(_("IPv4 address"), self.ip,
                               _("Enter the PC address with the number keys. Left and right switch fields.")),
            getConfigListEntry(_("PC name (optional)"), self.pc_name,
                               _("Press OK to enter a name. Leave it empty to use the name from Sunshine.")),
            getConfigListEntry(_("Resolution"), self.height,
                               _("Select the video resolution requested from Sunshine.")),
            getConfigListEntry(_("Frame rate"), self.fps,
                               _("Select the number of frames per second. 60 fps gives smoother motion.")),
            getConfigListEntry(_("Bitrate"), self.bitrate,
                               _("A higher bitrate improves picture quality but requires more bandwidth.")),
            getConfigListEntry(_("Video codec"), self.codec,
                               _("Prefer H.265 if both devices support it. H.264 remains available.")),
            getConfigListEntry(_("Forward gamepad"), self.gamepad,
                               _("Send input from one gamepad to the PC and enable mouse mode with Green.")),
        ], session=session, fullUI=True)
        self["config"].onSelectionChanged.append(self.show_description)
        self.onLayoutFinish.append(self.show_description)

    def show_description(self):
        self["description"].setText(self.getCurrentDescription())
        self["footnote"].setText("")

    def keySave(self):
        address = ".".join(map(str, self.ip.value))
        if address in self.addresses:
            self["footnote"].setText(_("This PC is already in the list."))
            return

        same_pc = self.original and self.original.address == address
        try:
            server = Server(
                address,
                name=self.pc_name.value.strip(),
                app=self.original.app if same_pc else "Desktop",
                height=int(self.height.value),
                fps=int(self.fps.value),
                bitrate=int(self.bitrate.value),
                gamepad=self.gamepad.value,
                codec=self.codec.value,
            )
        except ValueError:
            self["footnote"].setText(_("Check the address and name."))
            return
        self.close(server)

    def remove(self):
        if self.original:
            self.session.openWithCallback(self.confirm_remove, MessageBox,
                                          _("Remove this PC from the list?"), type=MessageBox.TYPE_YESNO,
                                          default=False)

    def confirm_remove(self, confirmed):
        if confirmed:
            self.close(False)
