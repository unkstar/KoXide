# -*- coding: utf-8 -*-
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

class KoxideService(xbmc.Monitor):
    def __init__(self):
        self.addon = xbmcaddon.Addon()

    def onSettingsChanged(self):
        log("settings changed, re-syncing keymap")
        if sync_keymap():
            xbmcgui.Dialog().notification("KoXide", "快捷键已更新，重启 Kodi 生效", xbmcgui.NOTIFICATION_INFO, 4000)


if __name__ == "__main__":
    monitor = KoxideService()
    sync_keymap()
    while not monitor.abortRequested():
        if monitor.waitForAbort(2):
            break
