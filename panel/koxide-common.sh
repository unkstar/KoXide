# koxide-common.sh — 显示容器公共配置解析（/etc/koxide/display.conf + 动态副屏分辨率）
# 用法：. /usr/local/lib/koxide-common.sh

KOXIDE_PANEL_CONF=${KOXIDE_CONF:-/etc/koxide/panel.conf}
KOXIDE_DISPLAY_CONF=${KOXIDE_DISPLAY_CONF:-/etc/koxide/display.conf}

koxide_conf_get() {
    local file="$1" key="$2"
    [ -r "$file" ] || return 1
    sed -n "s/^[[:space:]]*${key}[[:space:]]*=[[:space:]]*//p" "$file" \
        | head -1 | sed 's/[[:space:]]*#.*$//;s/[[:space:]]*$//;s/^["'\'']//;s/["'\'']$//'
}

koxide_load_display_env() {
    # 1. 读取 /etc/koxide/display.conf（环境变量优先）
    local v
    if [ -z "${BACKEND:-}" ]; then
        v=$(koxide_conf_get "$KOXIDE_DISPLAY_CONF" BACKEND || true)
        BACKEND=${v:-wayland}
    fi
    if [ -z "${SOURCE_NAME:-}" ]; then
        v=$(koxide_conf_get "$KOXIDE_DISPLAY_CONF" SOURCE_NAME || true)
        SOURCE_NAME=${v:-$BACKEND}
    fi
    if [ -z "${PANEL_URL:-}" ]; then
        v=$(koxide_conf_get "$KOXIDE_DISPLAY_CONF" PANEL_URL || true)
        PANEL_URL=${v:-http://127.0.0.1/panel/index.html}
    fi
    if [ -z "${UI_SCALE:-}" ]; then
        v=$(koxide_conf_get "$KOXIDE_DISPLAY_CONF" UI_SCALE || true)
        UI_SCALE=${v:-2}
    fi
    if [ -z "${CHROME_EXTRA_ARGS:-}" ]; then
        CHROME_EXTRA_ARGS=$(koxide_conf_get "$KOXIDE_DISPLAY_CONF" CHROME_EXTRA_ARGS || true)
    fi
    if [ -z "${CHROME_PROFILE:-}" ]; then
        CHROME_PROFILE=$(koxide_conf_get "$KOXIDE_DISPLAY_CONF" CHROME_PROFILE || true)
    fi
    if [ -z "${CAPTURE_FPS:-}" ]; then
        v=$(koxide_conf_get "$KOXIDE_DISPLAY_CONF" CAPTURE_FPS || true)
        if [ -z "$v" ] || [ "$v" = "auto" ]; then
            v=$(koxide_conf_get "$KOXIDE_PANEL_CONF" capture_fps || true)
        fi
        v=$(echo "${v:-60}" | tr -dc '0-9')
        CAPTURE_FPS=${v:-60}
    fi

    # 2. 动态解析副屏分辨率：display.conf -> koxide-ctl status -> panel.conf -> 2048x1536
    local mode="${PANEL_MODE:-}"
    if [ -z "$mode" ]; then
        mode=$(koxide_conf_get "$KOXIDE_DISPLAY_CONF" PANEL_MODE || true)
    fi
    if [ -z "$mode" ] || [ "$mode" = "auto" ]; then
        if [ -x /usr/local/bin/koxide-ctl ]; then
            for _ in 1 2 3 4 5; do
                mode=$(/usr/local/bin/koxide-ctl status 2>/dev/null | sed -n 's/^mode *: *\([0-9][0-9]*x[0-9][0-9]*\).*/\1/p' | head -1)
                case "$mode" in
                    0x0|"") sleep 0.5 ;;
                    *x*) break ;;
                esac
            done
        fi
    fi
    if [ -z "$mode" ] || [ "$mode" = "auto" ] || [ "$mode" = "0x0" ]; then
        local pm
        pm=$(koxide_conf_get "$KOXIDE_PANEL_CONF" panel_mode || true)
        case "$pm" in *x*) mode="$pm" ;; esac
    fi
    case "$mode" in
        [0-9]*x[0-9]*)
            PANEL_W=${mode%x*}
            PANEL_H=${mode#*x}
            ;;
        *)
            PANEL_W=2048
            PANEL_H=1536
            ;;
    esac
    [ "${PANEL_W:-0}" -gt 0 ] 2>/dev/null || PANEL_W=2048
    [ "${PANEL_H:-0}" -gt 0 ] 2>/dev/null || PANEL_H=1536
    export BACKEND SOURCE_NAME PANEL_URL UI_SCALE CHROME_EXTRA_ARGS CHROME_PROFILE CAPTURE_FPS PANEL_W PANEL_H
}
