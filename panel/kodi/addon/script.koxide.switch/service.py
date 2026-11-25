# -*- coding: utf-8 -*-
import json
import xbmc
import xbmcaddon
import xbmcgui

try:
    from main import sync_keymap, log
except Exception:
    def sync_keymap():
        return False
    def log(m):
        pass


def reload_keymaps():
    try:
        xbmc.executeJSONRPC(json.dumps({
            "jsonrpc": "2.0", "id": 1,
            "method": "Input.ExecuteAction", "params": {"action": "reloadkeymaps"},
        }))
    except Exception as e:
        log("reloadkeymaps failed: %r" % (e,))


class KoxideService(xbmc.Monitor):
    def __init__(self):
        self.addon = xbmcaddon.Addon()

    def onSettingsChanged(self):
        log("settings changed, re-syncing keymap")
        if sync_keymap():
            reload_keymaps()
            xbmcgui.Dialog().notification("KoXide", "快捷键已更新", xbmcgui.NOTIFICATION_INFO, 4000)


if __name__ == "__main__":
    monitor = KoxideService()
    if sync_keymap():
        reload_keymaps()
    while not monitor.abortRequested():
        if monitor.waitForAbort(2):
            break
