// A link from ESPHome's web page to the Stone Age settings at /stone, for a
// device with stone_esp32's web_config. Put this file next to the YAML and add
//
//   web_server:
//     js_include: stone-link.js
//
// ESPHome serves it as /0.js and loads it before its own page. With a
// sorting group named "Stone Age" (common/stone-base.yaml has one), the link
// goes in that group's header. Without one, or if a new version of ESPHome's
// page draws its groups some other way, it stays a button in the corner.
const GROUP = "Stone Age";

function link(css) {
  const a = document.createElement("a");
  a.href = "/stone";
  a.textContent = "Stone Age settings";
  a.className = "stone-link";
  a.style.cssText = css;
  return a;
}

const corner = link(
  "position:fixed;right:1rem;bottom:1rem;z-index:1000;padding:.5rem .9rem;" +
    "border-radius:6px;background:#18181b;color:#fff;text-decoration:none;" +
    "font:600 14px system-ui,sans-serif;box-shadow:0 1px 4px rgba(0,0,0,.25)"
);
document.body.appendChild(corner);

// The group's header, inside the page's shadow roots: esp-app, then
// esp-entity-table, then a div.tab-header per group.
function header() {
  const table = document.querySelector("esp-app")?.shadowRoot?.querySelector("esp-entity-table");
  for (const h of table?.shadowRoot?.querySelectorAll(".tab-header") ?? []) {
    const name = [...h.childNodes]
      .filter((n) => n.nodeType === Node.TEXT_NODE)
      .map((n) => n.textContent)
      .join("")
      .trim();
    if (name === GROUP) return h;
  }
  return null;
}

// The page draws itself after this script, and again as entities arrive, so
// this keeps looking. Once the header holds the link, the corner one goes.
setInterval(() => {
  const h = header();
  if (h && !h.querySelector(".stone-link")) {
    h.style.display = "flex";
    h.append(
      link(
        "margin-left:auto;padding:.1em .7em;border:1px solid currentColor;" +
          "border-radius:999px;color:inherit;text-decoration:none;" +
          "font-size:.85em;font-weight:600;white-space:nowrap"
      )
    );
  }
  corner.hidden = !!h;
}, 1000);
