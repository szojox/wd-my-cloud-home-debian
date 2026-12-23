/* NAS cards added to the Overview grid (same PatternFly classes as Cockpit's own cards) */
(function () {
  "use strict";
  const NAMES = { platter: "Platter and disk activity", disk: "Flash on disk activity", breathe: "Breathing", heartbeat: "Heartbeat", double: "Double flash", spark: "Spark every 5 s", slow: "Slow blinking", fast: "Fast blinking", sos: "SOS", temp: "Temperature (number of flashes)", auto: "Auto (off at night)", on: "Always on", dim: "Dim", night: "Barely visible", off: "Off" };
  const TIMES = [[5, "5 minutes"], [10, "10 minutes"], [20, "20 minutes"], [30, "30 minutes"], [60, "1 hour"], [120, "2 hours"], [0, "never"]];
  const WITH_BRIGHTNESS = ["on", "platter"];
  const el = (t, k, x) => { const e = document.createElement(t); if (k) e.className = k; if (x !== undefined) e.textContent = x; return e; };
  const l = (x, m) => x.toFixed(m);
  const gb = b => b >= 1e12 ? l(b / 1e12, 2) + " TB" : b >= 1e9 ? l(b / 1e9, b < 1e10 ? 1 : 0) + " GB" : Math.round(b / 1e6) + " MB";
  const since = s => s >= 86400 ? Math.floor(s / 86400) + " d " + Math.floor(s % 86400 / 3600) + " h" : s >= 3600 ? Math.floor(s / 3600) + " h " + Math.floor(s % 3600 / 60) + " min" : Math.floor(s / 60) + " min";
  // --- PatternFly building blocks
  const card = (id, title) => { const k = el("div", "pf-v6-c-card nas-card"); k.id = "nas-" + id; const t = el("div", "pf-v6-c-card__title"); t.append(el("div", "pf-v6-c-card__title-text", title));
    const c = el("div", "pf-v6-c-card__body"), tab = el("table", "pf-v6-c-table pf-m-grid-md pf-m-compact"), b = el("tbody", "pf-v6-c-table__tbody"), f = el("div", "pf-v6-c-card__footer"); tab.append(b); c.append(tab); k.append(t, c, f); return { k, b, f, w: {} }; };
  const row = (K, id, name) => { const r = el("tr", "pf-v6-c-table__tr"), h = el("th", "pf-v6-c-table__th", name), d = el("td", "pf-v6-c-table__td"); h.scope = "row"; h.id = K.k.id + "-" + id; r.append(h, d); K.b.append(r); K.w[id] = { r, h, d }; return d; };
  const text = (K, id, x, cls) => { const d = K.w[id].d; if (!d.firstChild || d.firstChild.nodeType !== 1 || d.firstChild.tagName !== "SPAN") d.replaceChildren(el("span")); d.firstChild.textContent = x; d.firstChild.className = cls || ""; };
  const bar = (K, id, pct, label) => { const w = K.w[id]; if (!w.p) { const p = el("div", "pf-v6-c-progress pf-m-outside pf-m-singleline pf-m-sm"), s = el("div", "pf-v6-c-progress__status"), m = el("span", "pf-v6-c-progress__measure"), b = el("div", "pf-v6-c-progress__bar"), i = el("div", "pf-v6-c-progress__indicator");
      b.setAttribute("role", "progressbar"); b.setAttribute("aria-valuemin", 0); b.setAttribute("aria-valuemax", 100); b.setAttribute("aria-labelledby", w.h.id); s.append(m); b.append(i); p.append(s, b); w.d.replaceChildren(p); w.p = { p, m, b, i }; }
    w.p.m.textContent = label; w.p.i.style.width = pct + "%"; w.p.b.setAttribute("aria-valuenow", pct); w.p.b.setAttribute("aria-valuetext", label); w.p.p.classList.toggle("pf-m-danger", pct >= 98); w.p.p.classList.toggle("pf-m-warning", pct >= 90 && pct < 98); };
  const button = (x, f, link) => { const b = el("button", "pf-v6-c-button pf-m-link pf-m-inline"); b.type = "button"; b.append(el("span", "pf-v6-c-button__text", x)); b.onclick = f; return b; };
  const select = (K, id, options) => { const s = el("select", "nas-field"); s.setAttribute("aria-labelledby", K.w[id].h.id); for (const [w, n] of options) { const o = el("option", "", n); o.value = w; s.append(o); } K.w[id].d.append(s); return s; };
  // --- cards
  const D = card("disk", "Disk"); row(D, "state", "State"); row(D, "health", "Health"); row(D, "temp", "Temperature"); row(D, "time", "Spin down after"); const sTime = select(D, "time", TIMES);
  const M = card("space", "Space"); row(M, "free", "Free for data"); row(M, "data", "Data"); row(M, "system", "System");
  const V = card("vpn", "VPN"); row(V, "vps", "Server"); row(V, "ts", "Tailscale"); row(V, "ip", "NAS address in the VPN"); row(V, "others", "Other devices online");
  const S = card("system", "System"); row(S, "temp", "Temperature"); row(S, "cpu", "CPU"); row(S, "ram", "Memory"); row(S, "time", "Uptime");
  const L = card("led", "LED"); row(L, "mode", "Mode"); const sMode = select(L, "mode", Object.entries(NAMES)); row(L, "bright", "Brightness"); const rBright = el("input"); rBright.type = "range"; rBright.min = 5; rBright.max = 255; rBright.setAttribute("aria-labelledby", L.w.bright.h.id); L.w.bright.d.append(rBright);
  const B = card("samba", "Samba"); const cards = [D, M, V, S, L, B]; V.k.hidden = true;
  const msg = el("div", "nas-bad"); msg.setAttribute("role", "status");
  const sleepNow = button("Spin down now", () => run(D, ["sleep"])); D.f.append(sleepNow); B.f.append(button("Shares and passwords", () => cockpit.jump("/file-sharing"))); M.f.append(button("Browse files", () => cockpit.jump("/files")));
  const controls = [sleepNow, sTime, sMode, rBright], lock = b => controls.forEach(e => { e.disabled = b; });
  let busy = false, pending = false, timer = null;
  function run(K, args) { busy = true; msg.remove(); lock(true);
    cockpit.spawn(["/usr/local/sbin/nas-panel"].concat(args), { superuser: "require", err: "message" })
      .catch(e => { msg.textContent = e.problem === "access-denied" ? "Turn on administrative access at the top of the page." : "Failed: " + (e.message || e.problem); K.f.append(msg); })
      .finally(() => { busy = false; refresh(); }); }
  sTime.onchange = () => run(D, ["spindown", sTime.value]);
  sMode.onchange = rBright.onchange = () => run(L, ["led", sMode.value].concat(WITH_BRIGHTNESS.includes(sMode.value) ? [rBright.value] : []));
  function show(o) {
    const A = "needs administrative access"; lock(!o.root); const d = o.disk;
    if (d) { const s = d.smart || {}, ok = s.healthy && !s.bad_sectors; text(D, "state", d.spinning ? "spinning" : "asleep"); text(D, "health", s.healthy === undefined ? "–" : ok ? "good" : "check the disk", s.healthy === undefined ? "" : ok ? "nas-ok" : "nas-bad"); text(D, "temp", s.temp === undefined ? "–" : s.temp + " °C" + (d.spinning ? "" : " (before sleep)"), s.temp >= 55 ? "nas-warning" : "");
      if (document.activeElement !== sTime) { if (![...sTime.options].some(x => +x.value === d.minutes)) { const x = el("option", "", d.minutes + " min"); x.value = d.minutes; sTime.append(x); } sTime.value = d.minutes; } sleepNow.disabled = !o.root || !d.spinning; }
    else { text(D, "state", A); text(D, "health", "–"); text(D, "temp", "–"); }
    const m = o.space, used = x => Math.round((x.total - x.free) / x.total * 100); text(M, "free", m.data ? gb(m.data.free) : "not mounted", m.data && used(m.data) < 98 ? "" : "nas-bad"); if (m.data) bar(M, "data", used(m.data), used(m.data) + "% of " + gb(m.data.total)); bar(M, "system", used(m.system), used(m.system) + "% of " + gb(m.system.total));
    const v = o.vpn, up = v.ms != null; V.k.hidden = !v.address && !v.state; V.w.vps.r.hidden = !v.address; ["ts", "ip", "others"].forEach(x => { V.w[x].r.hidden = !v.state; }); text(V, "vps", up ? "works, " + Math.round(v.ms) + " ms" : "no answer", up ? "nas-ok" : "nas-bad"); text(V, "ts", v.state === "Running" ? "connected" : v.state || "not running", v.state === "Running" ? "" : "nas-bad"); text(V, "ip", v.ip || "–"); text(V, "others", String(v.devices ?? "–"));
    const s = o.system, cpu = Math.min(100, Math.round(s.load / 4 * 100)), ram = Math.round((s.ram - s.ramFree) / s.ram * 100); text(S, "temp", Math.round(s.temp) + " °C", s.temp >= 80 ? "nas-bad" : s.temp >= 72 ? "nas-warning" : ""); bar(S, "cpu", cpu, cpu + "%, " + s.mhz + " MHz"); bar(S, "ram", ram, Math.round((s.ram - s.ramFree) / 1048576) + " / " + Math.round(s.ram / 1048576) + " MiB"); text(S, "time", since(s.uptime));
    if (document.activeElement !== sMode) sMode.value = o.led.mode; if (document.activeElement !== rBright) rBright.value = o.led.brightness; L.w.bright.r.hidden = !WITH_BRIGHTNESS.includes(sMode.value);
    const people = o.samba ? o.samba : null, key = JSON.stringify(people); if (B.key !== key) { B.key = key; B.b.replaceChildren(); B.w = {}; if (!people || !people.length) { row(B, "state", "Connections"); text(B, "state", people ? "nobody connected" : A); } else people.forEach(([u, k], i) => { row(B, "p" + i, u); text(B, "p" + i, k); }); }
  }
  function refresh() { if (busy || pending || cockpit.hidden) return; pending = true;
    cockpit.spawn(["/usr/local/sbin/nas-panel", "state"], { superuser: "try", err: "message" }).then(x => { if (!busy) show(JSON.parse(x)); }).catch(e => console.warn("nas-panel:", e.message || e.problem)).finally(() => { pending = false; }); }
  const tick = () => { clearInterval(timer); if (!cockpit.hidden) { refresh(); timer = setInterval(refresh, 6000); } };
  // React builds the grid, so the cards are added when it appears and after every rebuild
  const place = () => { const g = document.querySelector("#overview .ct-system-overview"); if (g && D.k.parentNode !== g) g.append(...cards.map(x => x.k)); };
  new MutationObserver(place).observe(document.getElementById("overview"), { childList: true, subtree: true }); place();
  cockpit.addEventListener("visibilitychange", tick); lock(true); tick();
})();
