"""Register Moonlight without loading the streaming UI at Enigma2 startup."""

from Plugins.Plugin import PluginDescriptor

from . import _


def main(session, **kwargs):
    from .browser import Moonlight

    session.open(Moonlight)


def Plugins(**kwargs):
    return PluginDescriptor(
        name="Moonlight",
        description=_("Moonlight client for low-latency cloud gaming"),
        icon="plugin.png",
        where=PluginDescriptor.WHERE_PLUGINMENU,
        fnc=main,
    )
