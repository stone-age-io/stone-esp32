// A link from ESPHome's web page to the Stone Age settings at /stone, for a
// device with stone_esp32's web_config. Put this file next to the YAML and add
//
//   web_server:
//     js_include: stone-link.js
//
// ESPHome serves it as /0.js and loads it before its own page. The link sits
// in the corner, outside ESPHome's elements, so a new version of ESPHome's
// page does not move or hide it.
const a = document.createElement("a");
a.href = "/stone";
a.textContent = "Stone Age settings";
a.style.cssText =
  "position:fixed;right:1rem;bottom:1rem;z-index:1000;padding:.5rem .9rem;" +
  "border-radius:6px;background:#18181b;color:#fff;text-decoration:none;" +
  "font:600 14px system-ui,sans-serif;box-shadow:0 1px 4px rgba(0,0,0,.25)";
document.body.appendChild(a);
