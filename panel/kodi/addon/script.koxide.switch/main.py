# -*- coding: utf-8 -*-
import os
import subprocess
import sys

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


def key_name(key):
    key = key.strip().lower()
    if len(key) == 1 and key.isalnum():
        return key
    if key.startswith("f") and key[1:].isdigit():
        return "f" + key[1:]
    return None


def keymap_line(spec, action):
    parts = [p.strip().lower() for p in (spec or "").split("+") if p.strip()]
    if not parts:
        return None
    key, mods = parts[-1], [m for m in parts[:-1] if m in ("ctrl", "alt", "shift")]
    name = key_name(key)
    if not name:
        log("unsupported key: %s" % key)
        return None
    attr = (' mod="%s"' % ",".join(mods)) if mods else ""
    body = "RunScript(script.koxide.switch%s)" % (("," + action) if action else "")
    return "      <%s%s>%s</%s>" % (name, attr, body, name)


def sync_keymap():
    menu_spec = ADDON.getSetting("switch_key") or "ctrl+alt+s"
    cycle_spec = ADDON.getSetting("cycle_key") or "ctrl+alt+z"
    lines = [l for l in (keymap_line(menu_spec, ""), keymap_line(cycle_spec, "cycle")) if l]
    if not lines:
        return False
    xml = ('<?xml version="1.0" encoding="UTF-8"?>\n<keymap>\n  <global>\n    <keyboard>\n'
           + "\n".join(lines) +
           "\n    </keyboard>\n  </global>\n</keymap>\n")
    try:
        d = os.path.dirname(KEYMAP)
        if not os.path.isdir(d):
            os.makedirs(d)
        with open(KEYMAP, "w") as f:
            f.write(xml)
        log("keymap written: %s / %s" % (menu_spec, cycle_spec))
        return True
    except Exception as e:
        log("keymap write failed: %r" % (e,))
        return False


def read_status():
    out = ctl("status")
    agents, holder = [], ""
    for line in out.splitlines():
        s = line.strip()
        if s.startswith("- "):
            agents.append(s[2:].strip())
        elif s.lower().startswith("holder"):
            holder = s.split(":", 1)[1].strip() if ":" in s else ""
    return agents, holder


def pick_source():
    agents, holder = read_status()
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


def cycle_source():
    agents, holder = read_status()
    if not agents:
        xbmcgui.Dialog().notification("KoXide", "没有可用的副屏源", xbmcgui.NOTIFICATION_WARNING, 3000)
        return
    if holder in agents:
        nxt = agents[(agents.index(holder) + 1) % len(agents)]
    else:
        nxt = agents[0]
    log("cycle: agents=%r holder=%r -> %r" % (agents, holder, nxt))
    ctl("switch", nxt)
    xbmcgui.Dialog().notification("KoXide", "切换到 " + nxt, xbmcgui.NOTIFICATION_INFO, 2000)


if __name__ == "__main__":
    sync_keymap()
    if len(sys.argv) > 1 and sys.argv[1] == "cycle":
        cycle_source()
    else:
        pick_source()
