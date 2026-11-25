# -*- coding: utf-8 -*-
import os
import subprocess
import xbmc
import xbmcaddon
import xbmcgui
import xbmcvfs

CTL = "/usr/local/bin/koxide-ctl"
KEYMAP = xbmcvfs.translatePath("special://userdata/keymaps/koxide.xml")
ADDON = xbmcaddon.Addon()


def log(msg):
    xbmc.log("[koxide] " + msg, xbmc.LOGINFO)


def ctl(*args):
    try:
        return subprocess.run([CTL] + list(args), capture_output=True, text=True, timeout=10).stdout
    except Exception as e:
        log("ctl failed: %r" % (e,))
        return ""


def build_keymap(spec):
    parts = [p.strip().lower() for p in (spec or "").split("+") if p.strip()]
    if not parts:
        return None
    key, mods = parts[-1], [m for m in parts[:-1] if m in ("ctrl", "alt", "shift")]
    if len(key) == 1 and key.isalnum():
        name = key
    elif key.startswith("f") and key[1:].isdigit():
        name = "f" + key[1:]
    else:
        log("unsupported key: %s" % key)
        return None
    attr = (' mod="%s"' % ",".join(mods)) if mods else ""
    return ("<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<keymap>\n  <global>\n    <keyboard>\n"
            "      <%s%s>RunScript(script.koxide.switch)</%s>\n"
            "    </keyboard>\n  </global>\n</keymap>\n" % (name, attr, name))


def sync_keymap():
    spec = ADDON.getSetting("switch_key") or "ctrl+alt+s"
    xml = build_keymap(spec)
    if not xml:
        return False
    try:
        d = os.path.dirname(KEYMAP)
        if not os.path.isdir(d):
            os.makedirs(d)
        with open(KEYMAP, "w") as f:
            f.write(xml)
        log("keymap written for %s" % spec)
        return True
    except Exception as e:
        log("keymap write failed: %r" % (e,))
        return False


def pick_source():
    out = ctl("status")
    if not out:
        xbmcgui.Dialog().ok("KoXide", "无法连接垫片（koxide-ctl status 无输出）")
        return
    agents, holder = [], ""
    for line in out.splitlines():
        s = line.strip()
        if s.startswith("- "):
            agents.append(s[2:].strip())
        elif s.lower().startswith("holder"):
            holder = s.split(":", 1)[1].strip() if ":" in s else ""
    log("agents=%r holder=%r" % (agents, holder))
    if not agents:
        xbmcgui.Dialog().ok("KoXide", "当前没有已注册的副屏源")
        return
    labels = [a + ("  （当前）" if a == holder else "") for a in agents]
    idx = xbmcgui.Dialog().select("副屏输入源", labels)
    if idx < 0:
        return
    ctl("switch", agents[idx])
    xbmcgui.Dialog().notification("KoXide", "切换到 " + agents[idx], xbmcgui.NOTIFICATION_INFO, 3000)


if __name__ == "__main__":
    sync_keymap()
    pick_source()
