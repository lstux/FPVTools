"use strict";

// Tools and Links tabs: lists copied once from the FPVTools site, then yours to edit.
// Also holds askForm(), the small dialog used for every add/edit form of the app.
// Needs h(), api(), send(), osd(), render().

// ------------------------------------------------------------ form dialog
// fields: [{name, label, type: "text" | "url" | "textarea" | "select", options: [[value, label]], required, max, placeholder, hint}]
// Resolves with {name: value} or null when cancelled.
function askForm(title, fields, values = {}) {
  return new Promise((resolve) => {
    const inputs = {};
    const rows = fields.map((f) => {
      const val = values[f.name] ?? f.default ?? "";
      let input;
      if (f.type === "textarea") input = h("textarea", { rows: 4, maxlength: f.max });
      else if (f.type === "select") input = h("select", {}, f.options.map(([v, l]) => h("option", { value: v }, l)));
      else input = h("input", { type: f.type || "text", maxlength: f.max });
      if (f.placeholder) input.placeholder = f.placeholder;
      if (f.required) input.required = true;
      input.value = val;
      input.classList.add("text-input");
      inputs[f.name] = input;
      return h("label", { class: "form-row" }, h("span", { class: "silk" }, f.label), input, f.hint ? h("small", { class: "dim" }, f.hint) : null);
    });
    let result = null;
    const dlg = h("dialog", { class: "board form-dialog" },
      h("form", { method: "dialog", onsubmit: () => { result = Object.fromEntries(fields.map((f) => [f.name, inputs[f.name].value.trim()])); } },
        h("h2", {}, title), rows,
        h("div", { class: "form-actions" },
          h("button", { class: "btn ghost", type: "button", onclick: () => dlg.close() }, "Cancel"),
          h("button", { class: "btn", type: "submit" }, "Save"))));
    dlg.addEventListener("close", () => { dlg.remove(); resolve(result); });
    document.body.append(dlg);
    dlg.showModal();
    const first = Object.values(inputs)[0];
    if (first) first.focus();
  });
}

// ------------------------------------------------------------ shared bits
const hostOf = (url) => { try { return new URL(url).hostname.replace(/^www\./, ""); } catch (_) { return ""; } };
let editing = false; // "edit" switch of the Tools and Links tabs (not remembered)

const editSwitch = (rerender) => h("span", { class: "dips edit-dips" },
  h("label", { class: "dip", title: "Show the add, edit and delete buttons" },
    h("input", { type: "checkbox", checked: editing, onchange: (e) => { editing = e.target.checked; rerender(); } }),
    h("span", { class: "dip-switch", "aria-hidden": "true" }),
    h("span", { class: "dip-text" }, "Edit", h("span", { class: "dip-state", "aria-hidden": "true" }))));

const iconButton = (glyph, label, onclick, cls = "") => h("button", { class: "mini " + cls, type: "button", title: label, "aria-label": label, onclick }, glyph);

async function attempt(fn, rerender) {
  try { if ((await fn()) !== false) await rerender(); } catch (e) { osd(e.message, "error"); }
}

function linkCard(item, { tag, onEdit, onDelete }) {
  return h("li", { class: "link-item" },
    h("a", { class: "link-card", href: item.url, target: "_blank", rel: "noopener noreferrer" },
      h("span", { class: "lt" }, item.title),
      item.description ? h("span", { class: "ld" }, item.description) : null,
      h("span", { class: "lh mono" }, hostOf(item.url)),
      tag ? h("span", { class: "tag" }, tag) : null),
    editing ? h("span", { class: "row-actions card-actions" }, iconButton("✎", `Edit ${item.title}`, onEdit), iconButton("✕", `Delete ${item.title}`, onDelete, "danger")) : null);
}

// ------------------------------------------------------------ tools
const TOOL_FIELDS = [
  { name: "title", label: "Name", required: true, max: 120 },
  { name: "url", label: "Address", type: "url", required: true, max: 1000, placeholder: "https://…" },
  { name: "description", label: "Description", max: 400 },
  { name: "connection", label: "Connection tag", max: 40, placeholder: "USB série, fichier, USB…", hint: "Optional. Shown as a small tag on the card." },
  { name: "kind", label: "Kind", type: "select", options: [["online", "Online tool"], ["installed", "To install (not online)"]] },
];

function browserCapabilities() {
  const serial = "serial" in navigator, usb = "usb" in navigator;
  const line = (ok, text) => h("li", { class: ok ? "ok" : "ko" }, (ok ? "✓ " : "✗ ") + text);
  return h("section", { class: "board panel caps " + (serial ? "ok" : "ko") },
    h("h2", {}, serial ? "This browser can connect to the drone" : "This browser cannot connect to the drone"),
    h("p", { class: "dim" }, "The online tools run in the browser and talk to the flight controller (or receiver) plugged in USB through WebSerial and WebUSB. They open on another site: this app keeps none of their data.",
      serial ? "" : " Use Chrome, Chromium or Edge on a computer."),
    h("ul", {}, line(serial, "WebSerial (flight controllers, receivers)"), line(usb, "WebUSB (DFU updates, radios)")),
    h("p", { class: "dim small" }, "Plug the flight controller in USB before opening a tool, and close any other program using the port. On Linux the user must be in the ",
      h("code", {}, "dialout"), " group."));
}

async function viewTools() {
  document.title = "Tools · Fleet manager";
  const tools = await api("/api/tools");
  const rerender = () => viewTools();
  const add = (kind) => attempt(async () => {
    const v = await askForm("Add a tool", TOOL_FIELDS, { kind });
    if (!v) return false;
    await api("/api/tools", send("POST", v));
  }, rerender);
  const group = (kind, icon, title) => {
    const items = tools.filter((t) => t.kind === kind);
    return h("section", { class: "board panel link-group" },
      h("div", { class: "section-head" }, h("h2", {}, h("span", { "aria-hidden": "true" }, icon + " "), title, h("span", { class: "count" }, items.length)),
        editing ? h("button", { class: "btn ghost", type: "button", onclick: () => add(kind) }, "+ Add") : null),
      items.length
        ? h("ul", { class: "link-grid" }, items.map((t) => linkCard(t, {
          tag: t.connection,
          onEdit: () => attempt(async () => { const v = await askForm("Edit tool", TOOL_FIELDS, t); if (v) await api(`/api/tools/${t.id}`, send("PATCH", v)); }, rerender),
          onDelete: () => confirm(`Delete "${t.title}"?`) && attempt(() => api(`/api/tools/${t.id}`, { method: "DELETE" }), rerender),
        })))
        : h("p", { class: "dim" }, "Nothing here."));
  };
  render(
    h("div", { class: "page-head" }, h("h1", {}, "Tools"), h("p", {}, "Configure the drone from the browser", editSwitch(rerender))),
    browserCapabilities(), group("online", "🌐", "Online tools"), group("installed", "💾", "To install (not online)"));
}

// ------------------------------------------------------------ links
const SECTION_FIELDS = [
  { name: "icon", label: "Icon (an emoji)", max: 8, placeholder: "📡" },
  { name: "name", label: "Section name", required: true, max: 80 },
];
const LINK_FIELDS = TOOL_FIELDS.slice(0, 3);

async function viewLinks() {
  document.title = "Links · Fleet manager";
  const sections = await api("/api/links");
  const rerender = () => viewLinks();
  const total = sections.reduce((n, s) => n + s.links.length, 0);

  const filter = h("input", { type: "search", class: "text-input", placeholder: "Filter links…", "aria-label": "Filter links", autocomplete: "off" });
  const empty = h("p", { class: "dim", hidden: true }, "No link matches.");
  const blocks = sections.map((s, i) => {
    const items = s.links.map((l) => ({ l, el: linkCard(l, {
      onEdit: () => attempt(async () => { const v = await askForm("Edit link", LINK_FIELDS, l); if (v) await api(`/api/links/${l.id}`, send("PATCH", v)); }, rerender),
      onDelete: () => confirm(`Delete "${l.title}"?`) && attempt(() => api(`/api/links/${l.id}`, { method: "DELETE" }), rerender),
    }) }));
    const det = h("details", { class: "board link-group", open: i === 0 || editing },
      h("summary", {}, h("span", { class: "ic", "aria-hidden": "true" }, s.icon), h("span", { class: "nm" }, s.name), h("span", { class: "count" }, s.links.length)),
      editing ? h("div", { class: "section-tools" },
        h("button", { class: "btn ghost", type: "button", onclick: () => attempt(async () => { const v = await askForm("Add a link", LINK_FIELDS); if (v) await api(`/api/link-sections/${s.id}/links`, send("POST", v)); }, rerender) }, "+ Add a link"),
        h("button", { class: "btn ghost", type: "button", onclick: () => attempt(async () => { const v = await askForm("Edit section", SECTION_FIELDS, s); if (v) await api(`/api/link-sections/${s.id}`, send("PATCH", v)); }, rerender) }, "Rename"),
        h("button", { class: "btn ghost danger", type: "button", onclick: () => confirm(`Delete the section "${s.name}" and its ${s.links.length} links?`) && attempt(() => api(`/api/link-sections/${s.id}`, { method: "DELETE" }), rerender) }, "Delete section")) : null,
      h("ul", { class: "link-grid" }, items.map((x) => x.el)));
    return { det, items, wasOpen: det.open };
  });

  filter.addEventListener("input", () => {
    const q = filter.value.trim().toLowerCase();
    let shown = 0;
    for (const b of blocks) {
      let n = 0;
      for (const { l, el } of b.items) {
        const hit = !q || `${l.title} ${l.description} ${l.url}`.toLowerCase().includes(q);
        el.hidden = !hit;
        if (hit) n++;
      }
      b.det.hidden = n === 0;
      b.det.open = q ? n > 0 : b.wasOpen;
      shown += n;
    }
    empty.hidden = shown > 0;
  });
  blocks.forEach((b) => b.det.addEventListener("toggle", () => { if (!filter.value) b.wasOpen = b.det.open; }));

  render(
    h("div", { class: "page-head" }, h("h1", {}, "Links"), h("p", {}, `${total} links in ${sections.length} sections`, editSwitch(rerender))),
    h("section", { class: "board panel link-filter" }, filter,
      editing ? h("button", { class: "btn", type: "button", onclick: () => attempt(async () => { const v = await askForm("Add a section", SECTION_FIELDS); if (v) await api("/api/link-sections", send("POST", v)); }, rerender) }, "+ Add a section") : null),
    blocks.map((b) => b.det), empty);
}
