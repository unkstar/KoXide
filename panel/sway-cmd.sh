#!/bin/bash
export XDG_RUNTIME_DIR=/tmp/xdg
export SWAYSOCK=$(ls /tmp/xdg/sway-ipc.*.sock 2>/dev/null | head -1)
exec swaymsg "$@"