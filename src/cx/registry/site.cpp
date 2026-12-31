/**
 * @file site.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Rendering an index's website.
 */
#include "cx/registry/site.hpp"

#include "cx/formats/json.hpp"
#include "cx/project/manifest.hpp"
#include "cx/registry/search.hpp"
#include "cx/support/fs.hpp"
#include "cx/support/time.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <format>
#include <ranges>
#include <set>
#include <string_view>
#include <tuple>
#include <utility>

namespace cx::registry {
namespace {

constexpr std::size_t kFeedEntries = 50;

/// The rows of "New packages" and "Recently updated".
constexpr std::size_t kNews = 8;

/// How many packages the wall of the start page has a cube for.
constexpr std::size_t kWall = 150;

/// The colors and shapes of cx's banner: cobalt, a wall of cubes, square corners.
constexpr std::string_view kStyle =
    R"css(:root { color-scheme: light dark; --cobalt: #0b4fe0; --navy: #071a44; --sky: #a9dcff; --cyan: #35c4ff;
  --page: light-dark(#ffffff, #050d24); --text: light-dark(#071a44, #e6eeff); --line: light-dark(#d3dff7, #1b2d5c);
  --dim: light-dark(#4c5f8a, #97a9d3); --link: light-dark(#0b4fe0, #7db4ff); --code: light-dark(#eaf1ff, #0d1d45);
  --panel: light-dark(#f4f8ff, #0a1738); --display: Sora, "Avenir Next", "Segoe UI Variable Display", system-ui, sans-serif;
  --mono: "JetBrains Mono", ui-monospace, "SF Mono", "Cascadia Code", Menlo, Consolas, monospace; }
* { box-sizing: border-box; }
[hidden] { display: none !important; }
body { font: 16px/1.55 system-ui, sans-serif; margin: 0; background: var(--page); color: var(--text); }
.wrap { max-width: 76rem; margin: 0 auto; padding: 1.5rem 1.5rem 5rem; }
a { color: var(--link); text-decoration: none; }
a:hover { text-decoration: underline; }
:focus-visible { outline: 3px solid var(--cyan); outline-offset: 2px; }
h1, h2 { font-family: var(--display); letter-spacing: -.025em; overflow-wrap: anywhere; }
h1 { margin: 0 0 .5rem; line-height: 1.1; font-weight: 700; }
h2 { margin: 2.5rem 0 .75rem; font-size: 1.4rem; font-weight: 700; }
h3 { margin: 1.4rem 0 .3rem; font-size: .9rem; font-weight: 600; color: var(--dim); }
input { font: inherit; width: 100%; padding: .5rem .75rem; margin: 1rem 0; border: 1px solid var(--line);
  border-radius: 0; background: Field; color: FieldText; }
code, pre { font: .9em/1.5 var(--mono); background: var(--code); }
code { padding: .1em .35em; overflow-wrap: anywhere; }
pre { padding: .75rem 1rem; overflow-x: auto; }
pre code { padding: 0; background: none; overflow-wrap: normal; }
.table { overflow-x: auto; }
table { border-collapse: collapse; width: 100%; }
th, td { text-align: left; vertical-align: top; padding: .6rem 1rem .6rem 0; border-bottom: 1px solid var(--line); }
th { font-size: .9rem; color: var(--dim); }
.dim { color: var(--dim); }
ul { padding-left: 1.25rem; }
summary { cursor: pointer; }

.hero { position: relative; overflow: hidden; background: var(--cobalt); color: #fff; }
.hero > * { position: relative; max-width: 76rem; margin: 0 auto; padding: 0 1.5rem; }
.hero a, .hero .dim { color: #fff; }
.top { display: flex; flex-wrap: wrap; align-items: center; gap: .5rem 1.5rem; padding-block: 1.1rem !important; z-index: 1; }
.top .brand { display: flex; align-items: center; gap: .6rem; font: 700 1.15rem var(--display); }
.top .brand svg { width: 1.9rem; height: 1.9rem; }
.top form { flex: 0 1 20rem; margin-left: auto; }
.top input { margin: 0; padding: .4rem .75rem; }
.pitch, .name { z-index: 1; }
.pitch { display: flex; flex-direction: column; justify-content: center; min-height: 36rem; padding-bottom: 3rem !important;
  pointer-events: none; }
.pitch > * { pointer-events: auto; width: min(100%, 31rem); }
.pitch h1 { font-size: clamp(2.6rem, 5.2vw, 4.3rem); line-height: 1; margin-bottom: 1.1rem; }
.pitch p { font-size: 1.15rem; margin: 0 0 1rem; max-width: 27rem; }
.pitch a:not(.brand) { text-decoration: underline; text-underline-offset: .2em; }
.big { font-size: 1.15rem; padding: .85rem 1.1rem; border: 0; background: #fff; color: #071a44; margin: .5rem 0 1rem; }
.big::placeholder { color: #4c5f8a; }
.name { min-height: 17rem; pointer-events: none; display: flex; flex-direction: column; justify-content: center; padding-bottom: 2.5rem !important; }
.name > * { pointer-events: auto; width: min(100%, 40rem); }
.name h1 { font-size: clamp(2.2rem, 5vw, 3.6rem); }
.name h1 span { font-weight: 400; color: var(--sky); white-space: nowrap; }
.name p { font-size: 1.1rem; margin: 0 0 1.1rem; }

.wall { position: absolute !important; max-width: none !important; margin: 0 !important; padding: 0 !important;
  overflow: visible; width: min(42rem, 100vw - 36rem); aspect-ratio: 1; top: 50%;
  right: max(-1rem, 50% - 39rem); transform: translateY(-50%); clip-path: inset(-100vh -100vw -100vh 0); }
.name ~ .wall { width: 30rem; top: 60%; right: max(-3rem, 50% - 41rem); }
.wall .slots { --top: #0d50de; --left: #0a48cd; --right: #0941bc; }
.wall a { --top: #2f7bff; --left: #0a45c6; --right: #083aa8; }
.wall a use { transition: transform .18s ease-out; }
.wall a:hover, .wall a.hit { --top: #fff; --left: var(--sky); --right: var(--cyan); }
.wall a:hover use { transform: translateY(-22px); }
.wall a.hit use { transform: translateY(-10px); }
@media (prefers-reduced-motion: no-preference) {
  .wall a { animation: land .45s cubic-bezier(.2, .9, .3, 1.15) backwards; }
  .wall .d4 { animation-delay: .07s; } .wall .d5 { animation-delay: .14s; } .wall .d6 { animation-delay: .21s; }
  .wall .d7 { animation-delay: .28s; } .wall .d8 { animation-delay: .35s; }
  @keyframes land { from { transform: translateY(-120px); opacity: 0; } }
}

.copy { display: flex; align-items: stretch; margin: .35rem 0; min-width: 0; }
.copy pre { flex: 1 1 auto; margin: 0; min-width: 0; padding: .6rem .9rem; scrollbar-width: none; }
.copy button { font: 600 .85rem system-ui, sans-serif; border: 0; border-radius: 0; cursor: pointer;
  background: var(--cobalt); color: #fff; min-width: 5rem; }
.copy button:hover { background: #083aa8; }
.hero .copy, .install .copy { background: var(--navy); }
.hero .copy pre, .install .copy pre { background: none; color: #fff; }
.hero .copy { width: fit-content; max-width: 100%; }
.hero .copy pre { font-size: 1.05rem; padding: .8rem 1.1rem; }
.hero .copy button { background: #fff; color: var(--navy); }
.hero .copy button:hover, .install .copy button:hover { background: var(--sky); }
.install { background: #0a2258; color: #fff; }
.install > div { max-width: 76rem; margin: 0 auto; padding: 1.75rem 1.5rem 2.25rem; display: grid;
  grid-template-columns: minmax(0, 5fr) minmax(0, 3fr); gap: 0 3rem; }
.install pre { font-size: .82rem; }
.install h2 { margin: 0; }
.install h3 { color: var(--sky); }
.install .copy button { background: var(--cyan); color: var(--navy); }

.news { display: grid; grid-template-columns: repeat(auto-fit, minmax(18rem, 1fr)); gap: 0 2rem; }
.news ul { list-style: none; padding: 0; margin: 0; }
.news li { padding: .45rem 0; border-bottom: 1px solid var(--line); }
#packages tr:hover { background: var(--panel); box-shadow: -.75rem 0 var(--panel), -1rem 0 var(--cobalt); }
#packages td:first-child { overflow-wrap: anywhere; min-width: 11rem; font: 600 1.05rem/1.45 var(--display); }
#packages td:nth-child(2) { font: .9rem/1.7 var(--mono); color: var(--dim); }
#packages td:last-child { width: 100%; }
.package { display: grid; grid-template-columns: minmax(0, 1fr) 18rem; gap: 0 3.5rem; }
.package main > h2:first-child { margin-top: 1rem; }
.package aside { background: var(--panel); border-top: 6px solid var(--cobalt); padding: 1.25rem 1.5rem 1.5rem; align-self: start;
  margin-top: 1rem; }
.package aside h3:first-child { margin-top: 0; }
.package aside p { margin: 0; overflow-wrap: anywhere; }
.note { background: var(--panel); border-left: 6px solid var(--cyan); padding: .75rem 1rem; }
.outside { border-bottom: 1px solid var(--line); padding: 1rem 0; }
.outside p { margin: .1rem 0 .3rem; }
.outside strong { font: 600 1.05rem var(--display); }
.outside .source { display: grid; grid-template-columns: 11rem minmax(0, 1fr); gap: .75rem; align-items: center; }
@media (max-width: 62rem) {
  .pitch { min-height: 0; padding-block: 1.5rem 2rem !important; }
  .wall { display: block; position: relative !important; width: 100%; height: min(100vw, 40rem); aspect-ratio: auto;
    top: auto; right: auto; transform: none; clip-path: none; overflow: hidden; }
  .name ~ .wall { display: none; }
  .package, .install > div { grid-template-columns: minmax(0, 1fr); }
  .install h2 + h3 { margin-top: .75rem; }
  .install section + section { margin-top: 2rem; }
}
@media (max-width: 40rem) {
  .top form { flex-basis: 100%; }
  .outside .source { grid-template-columns: minmax(0, 1fr); gap: 0; }
  #packages td:first-child { min-width: 7.5rem; }
}
)css";

/// cx's mark: a hexagonal C around a cube.
constexpr std::string_view kMark =
    "<polyline points=\"86.6,-50 0,-100 -86.6,-50 -86.6,50 0,100 86.6,50\" fill=\"none\" stroke=\"#fff\" "
    "stroke-width=\"28\"/><path d=\"M0-46 39.8-23 0 0-39.8-23z\" fill=\"#fff\"/><path d=\"M-39.8-23 0 0V46L-39.8 23z\" "
    "fill=\"#a9dcff\"/><path d=\"M39.8-23 0 0V46L39.8 23z\" fill=\"#35c4ff\"/>";

/// The search and the copy buttons. The packages of the index are all in the page; those from outside are
/// loaded with the first search. Their texts are other people's: they only ever become text nodes.
constexpr std::string_view kScript = R"js("use strict";
const plain = text => text.toLowerCase().replaceAll("-", "_");

function copyable(text) {
  const box = document.createElement("div");
  box.className = "copy";
  const pre = box.appendChild(document.createElement("pre"));
  pre.appendChild(document.createElement("code")).textContent = text;
  addButton(box);
  return box;
}

function addButton(box) {
  if (!navigator.clipboard) return;
  const button = box.appendChild(document.createElement("button"));
  button.type = "button";
  button.textContent = "Copy";
  button.addEventListener("click", async () => {
    try {
      await navigator.clipboard.writeText(box.querySelector("code").textContent);
      button.textContent = "Copied";
    } catch {
      button.textContent = "Failed";
    }
    setTimeout(() => { button.textContent = "Copy"; }, 1500);
  });
}
for (const box of document.querySelectorAll(".copy")) addButton(box);

function link(text, address) {
  if (!/^https?:\/\//.test(address)) return document.createTextNode(text);
  const a = document.createElement("a");
  a.textContent = text;
  a.href = address;
  return a;
}

// 0 for the name itself, then names that start with the words, contain them, and descriptions; -1 for no match.
function rank(words, name, description) {
  const all = words.join("_");
  if (name === all) return 0;
  if (name.startsWith(all)) return 1;
  if (words.every(word => name.includes(word))) return 2;
  return words.every(word => name.includes(word) || description.includes(word)) ? 3 : -1;
}

// The command on the start page follows the cube one points at.
const command = document.querySelector("#wall-command code");
for (const cube of command ? document.querySelectorAll(".wall a") : []) {
  cube.addEventListener("pointerenter", () => { command.textContent = "cx add " + cube.dataset.name; });
}

const box = document.getElementById("search");
const list = document.getElementById("packages");
if (box && list) {
  const kShown = 30;
  const managers = { conan: "Conan", vcpkg: "vcpkg", xmake: "xmake" };
  const rows = [...list.rows].map(row => ({
    row, name: plain(row.cells[0].textContent), description: plain(row.cells[2].textContent) }));
  const cubes = [...document.querySelectorAll(".wall a")].map(cube => ({ cube, name: cube.dataset.name }));
  const outside = document.getElementById("outside");
  const results = document.getElementById("outside-results");
  const none = document.getElementById("none");
  const count = document.getElementById("outside-count");
  let others = null;
  let loading = null;

  function showOutside(words) {
    const found = [];
    for (const item of others) {
      const at = rank(words, plain(item.name), plain(item.description));
      if (at >= 0) found.push({ item, at });
    }
    found.sort((a, b) => a.at - b.at);
    results.replaceChildren(...found.slice(0, kShown).map(({ item }) => {
      const entry = document.createElement("div");
      entry.className = "outside";
      const title = entry.appendChild(document.createElement("p"));
      title.appendChild(document.createElement("strong")).appendChild(link(item.name, item.homepage));
      if (outside.dataset.repository) {
        const query = new URLSearchParams({ template: "request.yml", title: "Request " + item.name,
                                            url: item.homepage || item.from[0].url,
                                            vcpkg: item.from.map(source => source.manager + ": " + source.name).join(", ") });
        title.append(" · ", link("Request this package", outside.dataset.repository + "/issues/new?" + query));
      }
      entry.appendChild(document.createElement("p")).textContent = item.description;
      for (const source of item.from) {
        const line = entry.appendChild(document.createElement("div"));
        line.className = "source";
        const where = line.appendChild(document.createElement("span"));
        where.append(link(managers[source.manager], source.url), " ", source.version);
        line.appendChild(copyable(source.add));
      }
      return entry;
    }));
    count.textContent = found.length > kShown ? `The first ${kShown} of ${found.length}.` : "";
    outside.hidden = found.length === 0;
    return found.length;
  }

  function search() {
    const words = plain(box.value).split(/\s+/).filter(word => word);
    for (const element of document.querySelectorAll(".start")) element.hidden = words.length > 0;
    const ranked = rows.map((entry, at) => ({ entry, at, rank: words.length ? rank(words, entry.name, entry.description) : 0 }));
    ranked.sort((a, b) => a.rank - b.rank || a.at - b.at);
    const hits = new Set(words.length ? ranked.filter(at => at.rank >= 0).map(at => at.entry.row.cells[0].textContent) : []);
    for (const { cube, name } of cubes) cube.classList.toggle("hit", hits.has(name));
    if (command && hits.size) command.textContent = "cx add " + [...hits][0];
    let shown = 0;
    for (const { entry, rank } of ranked) {
      entry.row.hidden = rank < 0;
      shown += rank >= 0 ? 1 : 0;
      list.appendChild(entry.row);
    }
    if (outside && words.length && !others) {
      loading ??= fetch("outside.json").then(answer => answer.json())
        .then(answer => { others = answer.packages; }, () => { others = []; }).then(search);
    }
    let more = 0;
    if (outside && words.length && others) {
      more = showOutside(words);
    } else if (outside) {
      outside.hidden = true;
    }
    none.hidden = shown > 0 || !words.length;
    none.textContent = more ? "The index has no such package." : "No package matches.";
  }

  box.hidden = false;
  box.addEventListener("input", () => {
    history.replaceState(null, "", box.value ? "?q=" + encodeURIComponent(box.value) : location.pathname);
    search();
  });
  const asked = new URLSearchParams(location.search).get("q");
  if (asked) {
    box.value = asked;
    search();
  }
}
)js";

std::string code(std::string_view text) { return std::format("<code>{}</code>", escape_html(text)); }

/// The version `cx add` would choose: search_entry()'s.
const IndexVersion& newest(const SitePackage& package) {
    if (const auto entry = search_entry(package.name, package.versions)) {
        for (const auto& v : package.versions) {
            if (v.version.to_string() == entry->version) {
                return v;
            }
        }
    }
    return package.versions.back();
}

std::string date(std::int64_t seconds) { return time::format_rfc3339(seconds).substr(0, 10); }

using ChecksOf = std::map<std::pair<std::string, std::string>, std::vector<const Check*>>;

std::string platforms_cell(const IndexVersion& v, const std::vector<const Check*>& checks) {
    std::string out;
    for (const auto* check : checks) {
        out += std::format("{}<span title=\"checked {}\">{} {}</span>", out.empty() ? "" : "<br>", date(check->checked),
                           check->ok ? "&#10003;" : "&#10007; failed:", escape_html(check->platform));
    }
    for (const auto& platform : v.platforms) {
        out += std::format("{}{}", out.empty() ? "" : "<br>", code(platform));
    }
    return out.empty() ? "<span class=\"dim\">not recorded</span>" : out;
}

std::string package_link(const std::set<std::string>& known, const std::string& name, const std::string& root) {
    return known.contains(name)
               ? std::format("<a href=\"{}packages/{}/index.html\">{}</a>", root, escape_html(name), escape_html(name))
               : escape_html(name);
}

/// A command with a button that copies it (the script adds that).
std::string copyable(std::string_view text) {
    return std::format("<div class=\"copy\"><pre><code>{}</code></pre></div>\n", escape_html(text));
}

/// A link with its address as text, or nothing for an address that isn't one of the web.
std::string web_link(std::string_view url) {
    if (!is_web_link(url)) {
        return {};
    }
    auto text = url.substr(url.find("://") + 3);
    if (text.ends_with('/')) {
        text.remove_suffix(1);
    }
    return std::format("<a href=\"{}\">{}</a>", escape_html(url), escape_html(text));
}

/// The bar at the top of the hero. The start page has a larger search box of its own.
std::string header(const Site& site, const std::string& root, bool start) {
    std::string out = std::format("<header class=\"top\"><a class=\"brand\" href=\"{}index.html\">"
                                  "<svg viewBox=\"-122 -122 244 244\" aria-hidden=\"true\">{}</svg>{}</a>",
                                  root, kMark, escape_html(site.title));
    out += std::format("<a href=\"{}feed.xml\">New versions</a>", root);
    if (is_web_link(site.repository)) {
        out += std::format("<a href=\"{}\">Repository</a>", escape_html(site.repository));
    }
    if (site.account_link) {
        out += std::format("<a href=\"{}account\">Your account</a>", root);
    }
    if (!start) {
        out += std::format("<form action=\"{}index.html\"><input type=\"search\" name=\"q\" placeholder=\"Search "
                           "packages\" aria-label=\"Search packages\"></form>",
                           root);
    }
    return out + "</header>\n";
}

/**
 * The banner's wall of cubes around the mark, with a cube for each package and dark slots for those to come.
 * It repeats the list below it, so it is hidden from screen readers and the keyboard.
 */
std::string wall(const std::vector<std::string>& names) {
    constexpr int kWidth = 100; // from cube to cube, as in the banner
    constexpr int kHeight = 87;
    constexpr int kReach = 9; // rows and columns to each side: far more cells than kWall
    struct Cell {
        int row = 0;
        int x = 0;
        int distance = 0; // squared, from the mark
    };
    std::vector<Cell> cells;
    for (int row = -kReach; row <= kReach; ++row) {
        for (int column = -kReach; column <= kReach; ++column) {
            const int x = (column * kWidth) + (row % 2 == 0 ? 0 : kWidth / 2);
            // In half cubes: the mark covers the two rings of cells around the middle.
            const int away = std::max(2 * std::abs(row), std::abs(row) + (std::abs(x) * 2 / kWidth));
            if (away > 4) {
                const int y = row * kHeight;
                cells.push_back({.row = row, .x = x, .distance = (x * x) + (y * y)});
            }
        }
    }
    std::ranges::sort(cells, {}, [](const Cell& c) { return std::tuple{c.distance, c.row, c.x}; });
    cells.resize(std::min(cells.size(), names.size()));
    int half = 520; // of the drawing's side: the mark and the slots around it
    while (!cells.empty() && (half - 60) * (half - 60) < cells.back().distance) {
        half += 10;
    }
    // Alphabetical from the top left to the bottom right.
    std::ranges::sort(cells, {}, [](const Cell& c) { return std::pair{c.row, c.x}; });
    std::string out =
        std::format("<svg class=\"wall\" viewBox=\"-{0} -{0} {1} {1}\" aria-hidden=\"true\">\n", half, 2 * half);
    out += "<defs><g id=\"cube\">"
           "<path d=\"M0-56 48.5-28 0 0-48.5-28z\" fill=\"var(--top)\"/><path d=\"M-48.5-28 0 0V56L-48.5 28z\" "
           "fill=\"var(--left)\"/><path d=\"M48.5-28 0 0V56L48.5 28z\" fill=\"var(--right)\"/></g>\n"
           "<pattern id=\"slots\" class=\"slots\" width=\"100\" height=\"174\" patternUnits=\"userSpaceOnUse\">";
    for (int row = -1; row <= 3; ++row) {
        for (int x = row % 2 == 0 ? 0 : -50; x <= 150; x += kWidth) {
            out += std::format("<use href=\"#cube\" x=\"{}\" y=\"{}\"/>", x, row * kHeight);
        }
    }
    // Wider than the drawing: the style cuts it off at the text, or on a narrow screen at the edges.
    out += "</pattern></defs>\n<path d=\"M-2800-1400H2800V1400H-2800z\" fill=\"url(#slots)\"/>\n";
    out += "<path d=\"M0-262 227-131V131L0 262-227 131V-131z\" fill=\"#0b4fe0\"/>\n"
           "<g transform=\"scale(1.96)\">" +
           std::string{kMark} + "</g>\n";
    for (std::size_t i = 0; i < cells.size(); ++i) {
        const int ring = static_cast<int>(std::sqrt(cells[i].distance)) / kHeight; // the nearest land first
        out += std::format("<a class=\"d{}\" href=\"packages/{}/index.html\" data-name=\"{}\" tabindex=\"-1\">"
                           "<use href=\"#cube\" x=\"{}\" y=\"{}\"/></a>\n",
                           ring, escape_html(names[i]), escape_html(names[i]), cells[i].x, cells[i].row * kHeight);
    }
    return out + "</svg>\n";
}

/// The packages with a cube: all of them, or in a large index the latest.
std::vector<std::string> on_wall(const Site& site) {
    std::vector<const SitePackage*> packages;
    for (const auto& package : site.packages) {
        packages.push_back(&package);
    }
    if (packages.size() > kWall) {
        std::ranges::stable_sort(packages, std::ranges::greater{},
                                 [](const SitePackage* package) { return newest(*package).published.value_or(0); });
        packages.resize(kWall);
    }
    std::vector<std::string> out;
    for (const auto* package : packages) {
        out.push_back(package->name);
    }
    std::ranges::sort(out);
    return out;
}

/// The facts next to a package's text.
std::string sidebar(const SitePackage& package, const IndexVersion& shown, const Site& site) {
    std::string out;
    const auto fact = [&](std::string_view title, const std::string& html) {
        if (!html.empty()) {
            out += std::format("<h3>{}</h3>\n<p>{}</p>\n", title, html);
        }
    };
    fact("License", shown.license ? code(*shown.license) : "not recorded");
    if (shown.language && shown.standard) {
        fact("Language",
             std::format("{}{}", *shown.language == "c" ? "C" : "C++", shown.public_standard().value_or(0)));
    }
    if (shown.published) {
        fact("Published", date(*shown.published));
    }
    if (package.downloads) {
        fact("Downloads", std::format("{}", *package.downloads));
    }
    const auto repository = shown.url ? repository_of(*shown.url) : std::nullopt;
    if (shown.homepage && repository_of(*shown.homepage) != repository) {
        fact("Homepage", web_link(*shown.homepage));
    } else if (shown.homepage && !repository) {
        fact("Homepage", web_link(*shown.homepage));
    }
    if (repository) {
        fact("Repository", web_link(*repository));
    }
    if (is_web_link(site.repository)) {
        fact("Index entry", std::format("<a href=\"{}/blob/HEAD/{}\">{}</a>", escape_html(site.repository),
                                        escape_html(index_path(package.name)), escape_html(index_path(package.name))));
    }
    if (site.outside) {
        if (const auto also = site.outside->also.find(package.name); also != site.outside->also.end()) {
            std::string list;
            for (const auto& source : also->second) {
                list += std::format("{}<a href=\"{}\">{}</a> <span class=\"dim\">{}</span>", list.empty() ? "" : "<br>",
                                    escape_html(source.url),
                                    source.manager == "conan" ? "Conan" : escape_html(source.manager),
                                    escape_html(source.version));
            }
            fact("Also available in", list);
        }
    }
    return out;
}

/// The features of a version, and what each turns on.
std::string features(const IndexVersion& shown) {
    if (shown.features.empty()) {
        return {};
    }
    std::string out = "<h2>Features</h2>\n<ul>\n";
    for (const auto& [name, enables] : shown.features) {
        std::string list;
        for (const auto& item : enables) {
            list += (list.empty() ? "" : ", ") + code(item);
        }
        out += std::format("<li>{}{}{}</li>\n", code(name), name == "default" ? ", on unless you turn it off" : "",
                           list.empty() ? "" : ": " + list);
    }
    return out + "</ul>\n";
}

std::string package_page(const SitePackage& package, const Site& site, const std::set<std::string>& known,
                         const std::set<std::string>& dependents, const ChecksOf& checks) {
    // "packages/fmt/" is two levels down, "packages/acme/zlib/" three.
    const std::string root = package.name.contains('/') ? "../../../" : "../../";
    const auto& shown = newest(package);
    const auto version = shown.version.to_string();
    std::string hero = std::format("<div class=\"name\">\n<h1>{} <span>{}</span></h1>\n", escape_html(package.name),
                                   escape_html(version));
    if (shown.description) {
        hero += std::format("<p>{}</p>\n", escape_html(*shown.description));
    }
    hero += copyable("cx add " + package.name) + "</div>\n" + wall({});
    std::string body = "<div class=\"package\">\n<main>\n";
    body += std::format(
        "<p class=\"dim\">Or in <code>[dependencies]</code> of cx.toml:</p>\n{}",
        copyable(std::format(
            "{} = \"^{}\"", package.name.contains('/') ? std::format("\"{}\"", package.name) : package.name, version)));

    std::string advisories;
    std::string others; // about versions the index doesn't have
    std::size_t other_count = 0;
    std::map<std::string, std::string> ids_of; // version -> its advisories
    for (const auto& a : site.advisories) {
        if (a.package != package.name) {
            continue;
        }
        std::string affected;
        for (const auto& v : a.versions) {
            affected += (affected.empty() ? "" : ", ") + v;
            ids_of[v] += "<br>" + escape_html(a.id);
        }
        const auto id = a.url && is_web_link(*a.url)
                            ? std::format("<a href=\"{}\">{}</a>", escape_html(*a.url), escape_html(a.id))
                            : escape_html(a.id);
        if (affected.empty()) {
            others += std::format("<li>{}: {}</li>\n", id, escape_html(a.title));
            ++other_count;
        } else {
            advisories += std::format("<li>{}: {} <span class=\"dim\">(affects {})</span></li>\n", id,
                                      escape_html(a.title), escape_html(affected));
        }
    }

    body += "<h2>Versions</h2>\n<div class=\"table\"><table>\n<thead><tr><th>Version</th><th>Published</th>"
            "<th>Platforms</th></tr></thead>\n<tbody>\n";
    for (const auto& v : package.versions | std::views::reverse) {
        const auto text = v.version.to_string();
        const auto it = checks.find({package.name, text});
        const auto label = site.source_links
                               ? std::format("<a href=\"{}source/{}/{}/\">{}</a>", root, escape_html(package.name),
                                             escape_html(text), escape_html(text))
                               : escape_html(text);
        const auto ids = ids_of.find(text);
        const auto revision =
            v.revision == 1 ? std::string{} : std::format(" <span class=\"dim\">revision {}</span>", v.revision);
        body += std::format("<tr><td>{}{}{}{}</td><td>{}</td><td>{}</td></tr>\n", label, revision,
                            v.yanked ? " (yanked)" : "", ids == ids_of.end() ? "" : ids->second,
                            v.published ? date(*v.published) : "<span class=\"dim\">unknown</span>",
                            platforms_cell(v, it == checks.end() ? std::vector<const Check*>{} : it->second));
    }
    body += "</tbody></table></div>\n";
    if (!advisories.empty() || !others.empty()) {
        body += "<h2>Advisories</h2>\n";
        body +=
            advisories.empty() ? "<p>None is known for the versions above.</p>\n" : "<ul>\n" + advisories + "</ul>\n";
    }
    if (!others.empty()) {
        body += std::format("<details><summary>{} about other versions</summary>\n<ul>\n{}</ul>\n</details>\n",
                            other_count, others);
    }
    body += features(shown);

    if (!shown.dependencies.empty()) {
        body += "<h2>Dependencies</h2>\n<ul>\n";
        for (const auto& dep : shown.dependencies) {
            body += std::format("<li>{} {}{}{}{}</li>\n", package_link(known, dep.name, root), code(dep.requirement),
                                dep.optional ? " (optional)" : "", dep.build ? " (to build it)" : "",
                                dep.platform ? " on " + code(*dep.platform) : "");
        }
        body += "</ul>\n";
    }
    if (!dependents.empty()) {
        body += "<h2>Used by</h2>\n<ul>\n";
        for (const auto& name : dependents) {
            body += std::format("<li>{}</li>\n", package_link(known, name, root));
        }
        body += "</ul>\n";
    }
    if (package.readme) {
        body += std::format("<h2>README</h2>\n<pre>{}</pre>\n", escape_html(*package.readme));
    }
    body += std::format("</main>\n<aside>\n{}</aside>\n</div>\n", sidebar(package, shown, site));
    return site_page(std::format("{} - {}", package.name, site.title), root, body,
                     std::format("<div class=\"hero\">\n{}{}</div>\n", header(site, root, false), hero));
}

/// The packages that came last and those with a new version, newest first. An index whose packages all came
/// at once has no news.
std::string news(const Site& site, const std::set<std::string>& known) {
    struct Item {
        std::int64_t when = 0;
        const SitePackage* package = nullptr;
    };
    std::vector<Item> added;
    std::vector<Item> updated;
    for (const auto& package : site.packages) {
        std::optional<std::int64_t> first;
        std::optional<std::int64_t> last;
        for (const auto& v : package.versions) {
            if (v.published && !v.yanked) {
                first = std::min(first.value_or(*v.published), *v.published);
                last = std::max(last.value_or(*v.published), *v.published);
            }
        }
        if (first) {
            added.push_back({*first, &package});
            if (*last != *first) {
                updated.push_back({*last, &package});
            }
        }
    }
    if (std::ranges::all_of(added, [&](const Item& item) { return item.when == added.front().when; })) {
        added.clear();
    }
    const auto section = [&](std::string_view title, std::vector<Item>& items) -> std::string {
        if (items.empty()) {
            return {};
        }
        std::ranges::stable_sort(items, std::ranges::greater{}, &Item::when);
        items.resize(std::min(items.size(), kNews));
        std::string out = std::format("<section>\n<h2>{}</h2>\n<ul>\n", title);
        for (const auto& item : items) {
            out += std::format("<li>{} {} <span class=\"dim\">{}</span></li>\n",
                               package_link(known, item.package->name, ""),
                               escape_html(newest(*item.package).version.to_string()), date(item.when));
        }
        return out + "</ul>\n</section>\n";
    };
    const auto lists = section("New packages", added) + section("Recently updated", updated);
    return lists.empty() ? lists : "<div class=\"news start\">\n" + lists + "</div>\n";
}

/// How to get cx, below the hero.
std::string install() {
    return "<div class=\"install start\"><div>\n<section>\n<h2>Install cx</h2>\n<h3>Linux and macOS</h3>\n" +
           copyable("curl -LsSf https://github.com/AKJ7/cortex/releases/latest/download/install.sh | sh") +
           "<h3>Windows</h3>\n" +
           copyable("powershell -ExecutionPolicy Bypass -c \"irm "
                    "https://github.com/AKJ7/cortex/releases/latest/download/install.ps1 | iex\"") +
           "</section>\n<section>\n<h2>Build something</h2>\n<h3>A new project with a package</h3>\n" +
           copyable("cx new hello && cd hello && cx add fmt && cx run") + "<h3>In a project you have</h3>\n" +
           copyable("cx init --from CMakeLists.txt") + "</section>\n</div></div>\n";
}

std::string index_page(const Site& site, const std::set<std::string>& known) {
    const auto cubes = on_wall(site);
    std::string hero = "<div class=\"pitch\">\n";
    hero += site.intro
                ? "<h1>Packages for C&nbsp;and&nbsp;C++</h1>\n<p>Every cube is a library that "
                  "<a href=\"https://github.com/AKJ7/cortex\">cx</a> builds from source. Pick one and add it.</p>\n"
                : std::format("<h1>{}</h1>\n<p>Every cube is a package. Pick one and add it.</p>\n",
                              escape_html(site.title));
    hero += "<input id=\"search\" class=\"big\" type=\"search\" placeholder=\"Search packages\" aria-label=\"Search "
            "packages\" hidden>\n";
    if (!cubes.empty()) {
        // As in the banner, if it is there.
        const auto& first = known.contains("fmt") ? std::string{"fmt"} : cubes.front();
        hero += "<div id=\"wall-command\">" + copyable("cx add " + first) + "</div>\n";
    }
    hero += "</div>\n" + wall(cubes);
    const auto top =
        std::format("<div class=\"hero\">\n{}{}</div>\n{}", header(site, "", true), hero, site.intro ? install() : "");
    std::string body = "<main>\n";
    body += news(site, known);
    body += std::format("<h2 class=\"start\">All packages</h2>\n<p class=\"dim start\">{} packages · "
                        "<a href=\"index.json\">index.json</a>",
                        site.packages.size());
    if (is_web_link(site.repository)) {
        body +=
            std::format(" · <a href=\"{0}/blob/HEAD/CONTRIBUTING.md\">Add a package</a>", escape_html(site.repository));
    }
    body += "</p>\n<p id=\"none\" hidden></p>\n<div class=\"table\"><table>\n<tbody id=\"packages\">\n";
    for (const auto& package : site.packages) {
        const auto& shown = newest(package);
        body += std::format("<tr><td>{}</td><td>{}</td><td>{}</td></tr>\n", package_link(known, package.name, ""),
                            escape_html(shown.version.to_string()), escape_html(shown.description.value_or("")));
    }
    body += "</tbody></table></div>\n";
    if (site.outside) {
        body += std::format(
            "<section id=\"outside\" data-repository=\"{}\" hidden>\n<h2>Available through Conan, vcpkg or xmake</h2>\n"
            "<p class=\"note\">Not part of this index: nobody here has built or checked these. cx installs them with "
            "that package manager, in the version it has. <span class=\"dim\" id=\"outside-count\"></span></p>\n"
            "<div id=\"outside-results\"></div>\n</section>\n",
            is_web_link(site.repository) ? escape_html(site.repository) : "");
    }
    return site_page(site.title, "", body + "</main>\n", top);
}

std::string outside_json(const Outside& outside) {
    json::Array packages;
    for (const auto& package : outside.packages) {
        json::Array from;
        for (const auto& source : package.from) {
            from.emplace_back(json::Object{{"manager", source.manager},
                                           {"name", source.name},
                                           {"version", source.version},
                                           {"url", source.url},
                                           {"add", source.add}});
        }
        packages.emplace_back(json::Object{{"name", package.name},
                                           {"description", package.description},
                                           {"homepage", package.homepage},
                                           {"from", std::move(from)}});
    }
    return json::Value{json::Object{{"format_version", 1}, {"packages", std::move(packages)}}}.dump() + "\n";
}

std::string index_json(const Site& site) {
    json::Array packages;
    for (const auto& package : site.packages) {
        const auto& shown = newest(package);
        json::Object item{{"name", package.name}, {"version", shown.version.to_string()}};
        if (shown.description) {
            item.emplace_back("description", *shown.description);
        }
        if (shown.license) {
            item.emplace_back("license", *shown.license);
        }
        if (shown.homepage) {
            item.emplace_back("homepage", *shown.homepage);
        }
        if (package.downloads) {
            item.emplace_back("downloads", static_cast<std::int64_t>(*package.downloads));
        }
        packages.emplace_back(std::move(item));
    }
    return json::Value{json::Object{{"format_version", 1}, {"packages", std::move(packages)}}}.pretty() + "\n";
}

std::string feed(const Site& site) {
    struct Entry {
        std::int64_t published = 0;
        const SitePackage* package = nullptr;
        const IndexVersion* version = nullptr;
    };
    std::vector<Entry> entries;
    for (const auto& package : site.packages) {
        for (const auto& v : package.versions) {
            if (v.published && !v.yanked) { // an undated version isn't news
                entries.push_back({*v.published, &package, &v});
            }
        }
    }
    std::ranges::stable_sort(entries, std::ranges::greater{}, &Entry::published);
    entries.resize(std::min(entries.size(), kFeedEntries));
    const auto prefix = site.base_url.empty() ? std::string{} : site.base_url + "/";
    std::string out = std::format(
        "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n"
        "<feed xmlns=\"http://www.w3.org/2005/Atom\">\n  <title>{}</title>\n"
        "  <id>{}</id>\n  <author><name>{}</name></author>\n  <updated>{}</updated>\n"
        "  <link href=\"{}index.html\"/>\n",
        escape_html(site.title), escape_html(site.base_url.empty() ? "urn:cx:index" : site.base_url + "/feed.xml"),
        escape_html(site.title), time::format_rfc3339(entries.empty() ? 0 : entries.front().published),
        escape_html(prefix));
    for (const auto& e : entries) {
        const auto version = e.version->version.to_string();
        out += std::format(
            "  <entry>\n    <title>{0} {1}</title>\n    <id>urn:cx:{0}:{1}</id>\n    <updated>{2}</updated>\n"
            "    <link href=\"{3}packages/{0}/index.html\"/>\n    <summary>{4}</summary>\n  </entry>\n",
            escape_html(e.package->name), escape_html(version), time::format_rfc3339(e.published), escape_html(prefix),
            escape_html(e.version->description.value_or("")));
    }
    return out + "</feed>\n";
}

} // namespace

Result<std::vector<SitePackage>> collect_packages(const Storage& storage) {
    constexpr std::string_view kScopes = "scopes/";
    auto keys = storage.list();
    if (!keys) {
        return forward_error(keys);
    }
    std::vector<SitePackage> out;
    for (const auto& key : *keys) {
        // Package files are exactly where index_path() puts them ("fm/t/fmt"); that tells
        // them apart from config.toml, archives, overlays and signatures.
        const auto filename = key.substr(key.rfind('/') + 1);
        const auto name = key.starts_with(kScopes) ? key.substr(kScopes.size()) : filename; // "scopes/acme/zlib"
        if (!is_valid_name(filename) || !is_valid_package_name(name) || key != index_path(name)) {
            continue;
        }
        auto text = storage.read(key);
        if (!text) {
            return forward_error(text);
        }
        auto parsed = parse_index_file(text->value_or(""), name, key);
        if (!parsed) {
            return forward_error(parsed);
        }
        if (!parsed->empty()) {
            out.push_back({.name = name, .versions = current_revisions(*parsed), .revisions = std::move(*parsed)});
        }
    }
    std::ranges::sort(out, {}, &SitePackage::name);
    return out;
}

Result<std::vector<SitePackage>> collect_packages(const std::filesystem::path& root) {
    return collect_packages(LocalStorage{root});
}

std::optional<std::string> find_readme(const std::filesystem::path& dir) {
    constexpr std::size_t kMaxReadme = std::size_t{512} << 10U;
    const auto files = fs::list_files(dir, false);
    if (!files) {
        return std::nullopt;
    }
    for (const auto& file : *files) {
        auto name = file.filename().string();
        std::ranges::transform(name, name.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (name == "readme" || name.starts_with("readme.")) {
            auto text = fs::read_file(file);
            return text && text->size() <= kMaxReadme ? std::optional{std::move(*text)} : std::nullopt;
        }
    }
    return std::nullopt;
}

std::string escape_html(std::string_view text) {
    // For attributes as well as text.
    std::string out;
    for (const char c : text) {
        switch (c) {
        case '&': out += "&amp;"; break;
        case '<': out += "&lt;"; break;
        case '>': out += "&gt;"; break;
        case '"': out += "&quot;"; break;
        case '\'': out += "&#39;"; break;
        default: out += static_cast<unsigned char>(c) < 0x20 && c != '\n' && c != '\t' ? ' ' : c;
        }
    }
    return out;
}

std::string site_page(const std::string& title, const std::string& root, const std::string& body,
                      const std::string& top) {
    return std::format("<!DOCTYPE html>\n<html lang=\"en\">\n<head>\n<meta charset=\"utf-8\">\n"
                       "<meta name=\"viewport\" content=\"width=device-width, initial-scale=1\">\n"
                       "<meta name=\"theme-color\" content=\"#0b4fe0\">\n<title>{0}</title>\n"
                       "<link rel=\"icon\" type=\"image/svg+xml\" href=\"{1}logo.svg\">\n"
                       "<link rel=\"stylesheet\" href=\"{1}style.css\">\n"
                       "<link rel=\"alternate\" type=\"application/atom+xml\" href=\"{1}feed.xml\">\n"
                       "<script src=\"{1}site.js\" defer></script>\n</head>\n<body>\n"
                       "{2}<div class=\"wrap\">\n{3}</div>\n</body>\n</html>\n",
                       escape_html(title), root, top, body);
}

std::vector<std::string> addresses_of(const SitePackage& package) {
    const auto& shown = newest(package);
    std::vector<std::string> out;
    if (shown.homepage) {
        out.push_back(*shown.homepage);
    }
    if (auto repository = shown.url ? repository_of(*shown.url) : std::nullopt) {
        out.push_back(std::move(*repository));
    }
    return out;
}

std::map<std::string, std::string> render_site(const Site& site) {
    std::set<std::string> known;
    std::map<std::string, std::set<std::string>> dependents;
    for (const auto& package : site.packages) {
        known.insert(package.name);
        for (const auto& dep : newest(package).dependencies) {
            dependents[dep.name].insert(package.name);
        }
    }
    ChecksOf checks;
    for (const auto& check : site.checks) {
        checks[{check.name, check.version}].push_back(&check);
    }
    std::map<std::string, std::string> out;
    out["index.html"] = index_page(site, known);
    out["style.css"] = std::string{kStyle};
    out["site.js"] = std::string{kScript};
    out["logo.svg"] = std::format("<svg xmlns=\"http://www.w3.org/2000/svg\" viewBox=\"-150 -150 300 300\">"
                                  "<path d=\"M-150-150H150V150H-150z\" fill=\"#0b4fe0\"/>{}</svg>\n",
                                  kMark);
    out["index.json"] = index_json(site);
    if (site.outside) {
        out["outside.json"] = outside_json(*site.outside);
    }
    out["feed.xml"] = feed(site);
    for (const auto& package : site.packages) {
        out[std::format("packages/{}/index.html", package.name)] =
            package_page(package, site, known, dependents[package.name], checks);
    }
    return out;
}

} // namespace cx::registry
