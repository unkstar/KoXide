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
        r = subprocess.run([CTL] + list(args), capture_output=True, text=True, timeout=10)
        return r.returncode, r.stdout, r.stderr.strip()
    except Exception as e:
        log("ctl failed: %r" % (e,))
        return -1, "", str(e)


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


def parse_agent_token(raw):
    non_pres = "[non-preserving]" in raw
    name = raw.replace("[non-preserving]", "").replace("[invalid]", "").strip()
    return name, non_pres


def read_status():
    rc, out, _err = ctl("status")
    if rc != 0:
        return [], "", set()
    agents, holder, non_preserving = [], "", set()
    for line in out.splitlines():
        s = line.strip()
        if s.startswith("- "):
            name, np = parse_agent_token(s[2:].strip())
            if name:
                agents.append(name)
                if np:
                    non_preserving.add(name)
        elif s.lower().startswith("holder"):
            val = s.split(":", 1)[1].strip() if ":" in s else ""
            holder, np = parse_agent_token(val)
            if holder and np:
                non_preserving.add(holder)
    return agents, holder, non_preserving


def do_switch(target, holder, non_preserving):
    rc, _out, err = ctl("switch", target)
    if rc != 0:
        msg = "切换失败: %s (%s)" % (target, err or "无响应")
        log(msg)
        xbmcgui.Dialog().notification("KoXide", msg, xbmcgui.NOTIFICATION_ERROR, 5000)
        return False
    xbmcgui.Dialog().notification("KoXide", "切换到 " + target, xbmcgui.NOTIFICATION_INFO, 3000)
    return True


def pick_source():
    agents, holder, non_preserving = read_status()
    log("agents=%r holder=%r non_preserving=%r" % (agents, holder, list(non_preserving)))
    if not agents:
        xbmcgui.Dialog().ok("KoXide", "当前没有已注册的副屏源")
        return
    holder_will_lose = holder in non_preserving
    labels = []
    for a in agents:
        suffix = []
        if a == holder:
            suffix.append("当前")
        elif holder_will_lose:
            suffix.append("将终止当前 X 会话")
        if a in non_preserving:
            suffix.append("非会话保持")
        labels.append(a + (("  （" + "，".join(suffix) + "）") if suffix else ""))
    idx = xbmcgui.Dialog().select("副屏输入源", labels)
    if idx < 0:
        return
    do_switch(agents[idx], holder, non_preserving)


def cycle_source():
    agents, holder, non_preserving = read_status()
    if not agents:
        xbmcgui.Dialog().notification("KoXide", "没有可用的副屏源", xbmcgui.NOTIFICATION_WARNING, 3000)
        return
    if holder in agents:
        nxt = agents[(agents.index(holder) + 1) % len(agents)]
    else:
        nxt = agents[0]
    log("cycle: agents=%r holder=%r -> %r" % (agents, holder, nxt))
    do_switch(nxt, holder, non_preserving)


if __name__ == "__main__":
    sync_keymap()
    if len(sys.argv) > 1 and sys.argv[1] == "cycle":
        cycle_source()
    else:
        pick_source()
