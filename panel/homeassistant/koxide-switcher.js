/**
 * KoXide Home Assistant 副屏切源悬浮菜单卡片 (custom:koxide-switcher-card)
 * - 固定悬浮于仪表盘右上角，不占用网格空间；
 * - 完全通过 HA 后端 rest sensor + rest_command 与 koxide-api 通信，零浏览器跨域问题。
 */
class KoXideSwitcherCard extends HTMLElement {
  constructor() {
    super();
    this.attachShadow({ mode: "open" });
    this._config = {};
    this._hass = null;
    this._open = false;
    this._busy = false;
    this._msg = "";
    this._msgCls = "";
    this._lastSig = "";
    this._onDocClick = (e) => {
      if (!this._open) return;
      const path = e.composedPath ? e.composedPath() : [];
      if (!path.includes(this)) {
        this._open = false;
        this._render();
      }
    };
  }

  connectedCallback() {
    document.addEventListener("click", this._onDocClick, true);
  }

  disconnectedCallback() {
    document.removeEventListener("click", this._onDocClick, true);
  }

  setConfig(config) {
    this._config = Object.assign(
      {
        entity: "sensor.koxide_panel_source",
        switch_service: "rest_command.koxide_switch",
        cycle_service: "rest_command.koxide_cycle",
        revoke_service: "rest_command.koxide_revoke",
        top: "12px",
        right: "12px",
        label: "切源",
      },
      config || {}
    );
    this._lastSig = "";
    this._render();
  }

  set hass(hass) {
    this._hass = hass;
    const st = this._getStateObj();
    const sig = st
      ? `${st.state}|${st.last_updated}|${JSON.stringify(st.attributes?.agents || [])}`
      : "missing";
    if (sig !== this._lastSig) {
      this._lastSig = sig;
      this._render();
    }
  }

  getCardSize() {
    return 0;
  }

  _getStateObj() {
    return this._hass && this._config.entity
      ? this._hass.states[this._config.entity]
      : null;
  }

  _splitService(svc) {
    const parts = String(svc || "").split(".");
    return parts.length === 2 ? parts : ["rest_command", svc];
  }

  async _refreshEntity() {
    if (!this._hass || !this._config.entity) return;
    try {
      await this._hass.callService("homeassistant", "update_entity", {
        entity_id: this._config.entity,
      });
    } catch (_e) {
      // 静默忽略，等待下一次轮询
    }
  }

  async _callSwitch(agent) {
    if (this._busy || !this._hass) return;
    const st = this._getStateObj();
    const curHolder = st?.attributes?.holder || "";
    const curPreserving = st?.attributes?.holder_session_preserving !== false;
    if (curHolder === agent.name) {
      this._open = false;
      this._render();
      return;
    }
    if (curHolder && !curPreserving) {
      if (!window.confirm(`当前源 ${curHolder} 切走将终止其会话，确定切换？`)) {
        return;
      }
    }
    this._busy = true;
    this._msg = `正在切换至 ${agent.name} …`;
    this._msgCls = "";
    this._render();
    try {
      const [domain, service] = this._splitService(this._config.switch_service);
      await this._hass.callService(domain, service, { target: agent.name, wait: 6 });
      this._msg = `已切换至 ${agent.name}`;
      this._msgCls = "ok";
      await this._refreshEntity();
      setTimeout(() => {
        this._open = false;
        this._msg = "";
        this._render();
      }, 450);
    } catch (e) {
      this._msg = `切换失败: ${e?.message || e}`;
      this._msgCls = "err";
    } finally {
      this._busy = false;
      this._render();
    }
  }

  async _callCycle() {
    if (this._busy || !this._hass) return;
    this._busy = true;
    this._msg = "正在轮转到下一个源…";
    this._msgCls = "";
    this._render();
    try {
      const [domain, service] = this._splitService(this._config.cycle_service);
      await this._hass.callService(domain, service, { wait: 6 });
      this._msg = "已轮转到下一个源";
      this._msgCls = "ok";
      await this._refreshEntity();
      setTimeout(() => {
        this._open = false;
        this._msg = "";
        this._render();
      }, 450);
    } catch (e) {
      this._msg = `轮转失败: ${e?.message || e}`;
      this._msgCls = "err";
    } finally {
      this._busy = false;
      this._render();
    }
  }

  async _callRevoke() {
    if (this._busy || !this._hass) return;
    this._busy = true;
    this._msg = "正在进入待机画面…";
    this._msgCls = "";
    this._render();
    try {
      const [domain, service] = this._splitService(this._config.revoke_service);
      await this._hass.callService(domain, service, {});
      this._msg = "已进入待机画面";
      this._msgCls = "ok";
      await this._refreshEntity();
      setTimeout(() => {
        this._open = false;
        this._msg = "";
        this._render();
      }, 450);
    } catch (e) {
      this._msg = `操作失败: ${e?.message || e}`;
      this._msgCls = "err";
    } finally {
      this._busy = false;
      this._render();
    }
  }

  _render() {
    const st = this._getStateObj();
    const attrs = st?.attributes || {};
    const holder = attrs.holder || (st && st.state && st.state !== "standby" && st.state !== "unavailable" && st.state !== "unknown" ? st.state : "");
    const btnText = holder || (st && st.state === "standby" ? "待机" : this._config.label || "切源");
    const mode = attrs.mode || "--";
    const agents = Array.isArray(attrs.agents) ? attrs.agents : [];
    const top = this._config.top || "12px";
    const right = this._config.right || "12px";

    this.shadowRoot.innerHTML = `
      <style>
        :host {
          position: fixed;
          top: ${top};
          right: ${right};
          z-index: 999;
          display: block;
          width: auto;
          height: auto;
          margin: 0 !important;
          font-family: var(--paper-font-body1_-_font-family, system-ui, -apple-system, sans-serif);
          user-select: none;
          -webkit-user-select: none;
        }
        .wrap { position: relative; display: inline-flex; }
        .btn {
          display: inline-flex;
          align-items: center;
          gap: 7px;
          height: 36px;
          padding: 0 13px;
          border-radius: 10px;
          border: 1px solid var(--divider-color, rgba(255,255,255,.18));
          background: var(--card-background-color, #1c1f26);
          background: color-mix(in srgb, var(--card-background-color, #1c1f26) 86%, transparent);
          color: var(--primary-text-color, #eef3fa);
          font-family: inherit;
          font-size: 14px;
          font-weight: 500;
          line-height: 1;
          cursor: pointer;
          box-shadow: 0 4px 16px rgba(0,0,0,.32);
          backdrop-filter: blur(10px);
          -webkit-backdrop-filter: blur(10px);
          transition: border-color .15s, background .15s, transform .1s;
        }
        .btn:active { transform: scale(.97); }
        .btn.open, .btn:hover {
          border-color: var(--primary-color, #46a6ff);
        }
        .ic { color: var(--primary-color, #46a6ff); font-size: 15px; }
        .caret { font-size: 11px; opacity: .7; transition: transform .15s; }
        .btn.open .caret { transform: rotate(180deg); }
        .menu {
          position: absolute;
          top: calc(100% + 8px);
          right: 0;
          min-width: 248px;
          padding: 10px;
          border-radius: 14px;
          border: 1px solid var(--divider-color, rgba(255,255,255,.16));
          background: var(--card-background-color, #181d26);
          background: color-mix(in srgb, var(--card-background-color, #181d26) 96%, transparent);
          color: var(--primary-text-color, #eef3fa);
          box-shadow: 0 16px 40px rgba(0,0,0,.55);
          backdrop-filter: blur(12px);
          -webkit-backdrop-filter: blur(12px);
          display: ${this._open ? "block" : "none"};
        }
        .mhead {
          display: flex;
          align-items: center;
          justify-content: space-between;
          gap: 8px;
          padding: 2px 4px 8px;
          margin-bottom: 8px;
          border-bottom: 1px solid var(--divider-color, rgba(255,255,255,.12));
          font-size: 12px;
          color: var(--secondary-text-color, #9aa6b8);
        }
        .mhead b { color: var(--primary-text-color, #eef3fa); font-size: 13px; }
        .list { display: flex; flex-direction: column; gap: 6px; }
        .item {
          display: flex;
          align-items: center;
          justify-content: space-between;
          gap: 8px;
          width: 100%;
          padding: 11px 12px;
          border-radius: 10px;
          border: 1px solid var(--divider-color, rgba(255,255,255,.12));
          background: rgba(128,128,128,.08);
          color: var(--primary-text-color, #eef3fa);
          font-family: inherit;
          font-size: 14px;
          font-weight: 500;
          cursor: pointer;
          text-align: left;
          transition: border-color .12s, background .12s;
        }
        .item:hover { border-color: var(--primary-color, #46a6ff); }
        .item.active {
          border-color: #22c55e88;
          background: rgba(34,197,94,.14);
        }
        .item:disabled { opacity: .55; cursor: wait; }
        .name { display: flex; align-items: center; gap: 8px; min-width: 0; }
        .sdot {
          width: 8px; height: 8px; border-radius: 50%;
          background: rgba(150,165,185,.45); flex: none;
        }
        .item.active .sdot { background: #22c55e; box-shadow: 0 0 6px #22c55e; }
        .tags { display: flex; gap: 4px; flex: none; }
        .tag { font-size: 11px; padding: 2px 7px; border-radius: 999px; font-weight: 600; }
        .tag.ok { background: rgba(34,197,94,.2); color: #4ade80; }
        .tag.warn { background: rgba(245,158,11,.2); color: #fbbf24; }
        .tag.err { background: rgba(239,68,68,.2); color: #f87171; }
        .foot {
          display: flex;
          gap: 6px;
          margin-top: 9px;
          padding-top: 9px;
          border-top: 1px solid var(--divider-color, rgba(255,255,255,.12));
        }
        .foot button {
          flex: 1;
          height: 36px;
          border-radius: 9px;
          border: 1px solid var(--divider-color, rgba(255,255,255,.16));
          background: rgba(128,128,128,.12);
          color: var(--primary-text-color, #eef3fa);
          font-family: inherit;
          font-size: 13px;
          font-weight: 500;
          cursor: pointer;
        }
        .foot button:hover { border-color: var(--primary-color, #46a6ff); }
        .foot button.warn:hover { border-color: #ef4444; color: #f87171; }
        .foot button:disabled { opacity: .5; cursor: wait; }
        .msg {
          font-size: 12px;
          color: var(--secondary-text-color, #9aa6b8);
          padding: 6px 2px 0;
          min-height: 16px;
        }
        .msg.ok { color: #4ade80; }
        .msg.err { color: #f87171; }
      </style>
      <div class="wrap">
        <button class="btn ${this._open ? "open" : ""}" id="toggle" type="button" aria-haspopup="true" aria-expanded="${this._open}">
          <span class="ic">⇄</span>
          <span id="cur"></span>
          <span class="caret">▾</span>
        </button>
        <div class="menu" id="menu" role="menu">
          <div class="mhead">
            <b>副屏信号源</b>
            <span id="mode"></span>
          </div>
          <div class="list" id="list"></div>
          <div class="foot">
            <button type="button" id="cycle" ${this._busy ? "disabled" : ""}>轮转下一源</button>
            <button type="button" id="revoke" class="warn" ${this._busy ? "disabled" : ""}>待机</button>
          </div>
          <div class="msg ${this._msgCls}" id="msg"></div>
        </div>
      </div>
    `;

    const sr = this.shadowRoot;
    sr.getElementById("cur").textContent = btnText;
    sr.getElementById("mode").textContent = mode;
    sr.getElementById("msg").textContent = this._msg;

    sr.getElementById("toggle").addEventListener("click", (e) => {
      e.stopPropagation();
      this._open = !this._open;
      if (this._open) this._refreshEntity();
      this._render();
    });
    sr.getElementById("menu").addEventListener("click", (e) => e.stopPropagation());
    sr.getElementById("cycle").addEventListener("click", () => this._callCycle());
    sr.getElementById("revoke").addEventListener("click", () => this._callRevoke());

    const listEl = sr.getElementById("list");
    if (!agents.length) {
      const empty = document.createElement("div");
      empty.className = "msg";
      empty.textContent = st ? "暂无在线显示源" : `未找到实体 ${this._config.entity}`;
      listEl.appendChild(empty);
    } else {
      for (const a of agents) {
        const b = document.createElement("button");
        b.type = "button";
        b.className = "item" + (a.active ? " active" : "");
        b.disabled = this._busy;
        const nameWrap = document.createElement("span");
        nameWrap.className = "name";
        const dot = document.createElement("span");
        dot.className = "sdot";
        const label = document.createElement("span");
        label.textContent = a.name || "";
        nameWrap.appendChild(dot);
        nameWrap.appendChild(label);
        b.appendChild(nameWrap);

        const tags = document.createElement("span");
        tags.className = "tags";
        if (a.active) {
          const t = document.createElement("span");
          t.className = "tag ok";
          t.textContent = "当前";
          tags.appendChild(t);
        }
        if (a.session_preserving === false) {
          const t = document.createElement("span");
          t.className = "tag warn";
          t.textContent = "重建";
          tags.appendChild(t);
        }
        if (a.invalid) {
          const t = document.createElement("span");
          t.className = "tag err";
          t.textContent = "异常";
          tags.appendChild(t);
        }
        b.appendChild(tags);
        b.addEventListener("click", () => this._callSwitch(a));
        listEl.appendChild(b);
      }
    }
  }
}

if (!customElements.get("koxide-switcher-card")) {
  customElements.define("koxide-switcher-card", KoXideSwitcherCard);
}
