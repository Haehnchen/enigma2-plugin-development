from functools import lru_cache
from gettext import translation
from pathlib import Path

from Components.International import international


ROOT = Path(__file__).parent


def skin_xml(name):
    return (ROOT / "skins" / f"{name}.xml").read_text(encoding="utf-8")


@lru_cache(maxsize=16)
def catalog(locale):
    return translation("Moonlight", ROOT / "locale", languages=[locale], fallback=True)


def _(message):
    return catalog(international.getLocale()).gettext(message)
