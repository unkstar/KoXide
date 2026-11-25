# -*- coding: utf-8 -*-
import subprocess
import xbmc
import xbmcgui

CTL = "/usr/local/bin/koxide-ctl"

def log(msg):
    xbmc.log("[koxide] " + msg, xbmc.LOGINFO)

def ctl(*args):
    try:
        return subprocess.run([CTL] + list(args), capture_output=True, text=True, timeout=10).stdout
    except Exception as e:
        log("ctl failed: %r" % (e,))
        return ""

def main():
    out = ctl("status")
    if not out:
        xbmcgui.Dialog().ok("KoXide", "无法连接垫片（koxide-ctl status 无输出）")
        return
    agents = []
    holder = ""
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
        log("cancelled")
        return
    target = agents[idx]
    log("switch -> %s" % target)
    ctl("switch", target)
    xbmcgui.Dialog().notification("KoXide", "切换到 " + target, xbmcgui.NOTIFICATION_INFO, 3000)

if __name__ == "__main__":
    main()
