// The cx book's behavior on top of Doxygen's pages: the full-text search, the collapsible
// panels, the phone layout's top bar and drawer, previous/next links and links to headings. cx.css styles all of it.
// Loaded at the end of every page by docs/theme/footer.html.
//
// The search replaces Doxygen's own (SEARCHENGINE = NO), which only knows headings and, in
// 1.18, never starts with DISABLE_INDEX = YES: init_search() waits for a `doxygen-config`
// element that Doxygen doesn't write then. The index is built in the browser from the book's
// own pages when the search is first opened, so building the book needs no extra step.
(() => {
    const root = document.documentElement;
    const sideNav = document.getElementById("side-nav");
    if (!sideNav) {
        return;
    }

    const element = (tag, properties = {}, ...children) => {
        const e = Object.assign(document.createElement(tag), properties);
        e.append(...children);
        return e;
    };
    const icon = (path) =>
        `<svg viewBox="0 0 24 24" width="22" height="22" aria-hidden="true" fill="none" stroke="currentColor" ` +
        `stroke-width="2" stroke-linecap="round" stroke-linejoin="round">${path}</svg>`;
    const kSearchIcon = icon('<circle cx="11" cy="11" r="7"/><path d="m20 20-3.5-3.5"/>');
    const iconButton = (id, label, svg) => {
        const b = element("button", { type: "button", id, className: "cx-icon-button", innerHTML: svg });
        b.setAttribute("aria-label", label);
        return b;
    };

    // --- the chapters -------------------------------------------------------------------

    // Doxygen's navigation tree has [title, url, children] nodes; children may be the name of
    // a script that defines them as a global variable of that name.
    const childrenOf = (node) => {
        const children = node[2];
        if (typeof children !== "string") {
            return Promise.resolve(children ?? []);
        }
        return new Promise((resolve) => {
            const done = () => resolve(window[children.replace(/^.*\//, "")] ?? []);
            document.head.append(element("script", { src: `${children}.js`, onload: done, onerror: done }));
        });
    };

    /** Every chapter in reading order: { title, url, headings: [{ title, url }] }. */
    const loadChapters = async () => {
        const chapters = [];
        const visit = async (node, chapter) => {
            const [title, url] = node;
            let current = chapter;
            if (url && url.includes("#")) {
                chapter?.headings.push({ title, url });
            } else if (url && !chapters.some((c) => c.url === url)) {
                current = { title, url, headings: [] };
                chapters.push(current);
            }
            for (const child of await childrenOf(node)) {
                await visit(child, current);
            }
        };
        // The tree's root is the book itself, with the same URL as its main page.
        for (const child of await childrenOf(window.NAVTREE?.[0] ?? [])) {
            await visit(child, undefined);
        }
        return chapters;
    };
    let chaptersPromise;
    const chapters = () => (chaptersPromise ??= loadChapters());

    // --- search: the index --------------------------------------------------------------

    const clean = (text) => text.replace(/\s+/g, " ").trim();
    const entry = (chapter, title, url, text) => ({
        chapter: chapter.title,
        title,
        url,
        text,
        lowerChapter: chapter.title.toLowerCase(),
        lowerTitle: title.toLowerCase(),
        lowerText: text.toLowerCase(),
    });

    /** Splits a chapter's page at its headings into one entry per section. */
    const readSections = (chapter, html) => {
        const page = new DOMParser().parseFromString(html, "text/html");
        const sections = [{ title: chapter.title, url: chapter.url, text: "" }];
        const visit = (parent) => {
            for (const node of parent.childNodes) {
                if (node.nodeType === Node.ELEMENT_NODE && node.matches(".doxsection")) {
                    const id = node.querySelector("a.anchor")?.id;
                    sections.push({
                        title: clean(node.textContent),
                        url: id ? `${chapter.url}#${id}` : chapter.url,
                        text: "",
                    });
                } else if (node.nodeType === Node.ELEMENT_NODE && node.querySelector(".doxsection")) {
                    visit(node);
                } else if (node.nodeType !== Node.COMMENT_NODE) {
                    sections.at(-1).text += ` ${node.textContent}`;
                }
            }
        };
        const contents = page.querySelector("div.contents");
        if (contents) {
            visit(contents);
        }
        return sections.map((s) => entry(chapter, s.title, s.url, clean(s.text)));
    };

    const headingsOnly = (chapter) => [
        entry(chapter, chapter.title, chapter.url, ""),
        ...chapter.headings.map((h) => entry(chapter, h.title, h.url, "")),
    ];

    // Browsers don't let a page opened from disk read its neighbors, so there the search only
    // knows what the navigation tree has: chapters and headings.
    const fromDisk = location.protocol === "file:";
    const loadIndex = async () => {
        const all = await chapters();
        const read = async (chapter) => {
            if (fromDisk) {
                return headingsOnly(chapter);
            }
            try {
                const response = await fetch(chapter.url);
                return response.ok ? readSections(chapter, await response.text()) : headingsOnly(chapter);
            } catch {
                return headingsOnly(chapter);
            }
        };
        return (await Promise.all(all.map(read))).flat();
    };
    let indexPromise;
    const searchIndex = () => (indexPromise ??= loadIndex());

    // --- search: matching ---------------------------------------------------------------

    const isWord = (c) => c !== undefined && /[\p{L}\p{N}_]/u.test(c);

    /** How well `term` matches `text`: 0 not at all, 1 inside a word, 2 at its start, 3 a whole word. */
    const matchQuality = (text, term) => {
        let best = 0;
        for (let at = text.indexOf(term); at !== -1 && best < 3; at = text.indexOf(term, at + 1)) {
            const starts = !isWord(term[0]) || !isWord(text[at - 1]);
            const ends = !isWord(term.at(-1)) || !isWord(text[at + term.length]);
            best = Math.max(best, starts ? (ends ? 3 : 2) : 1);
        }
        return best;
    };

    /** The sections that contain every term, best first (ties keep the book's order). */
    const findMatches = (entries, query) => {
        const phrase = clean(query).toLowerCase();
        const terms = [...new Set(phrase.split(" ").filter(Boolean))];
        if (terms.length === 0) {
            return { terms, matches: [] };
        }
        const matches = [];
        for (const e of entries) {
            let score = 0;
            const found = terms.every((term) => {
                const s =
                    20 * matchQuality(e.lowerTitle, term) +
                    6 * matchQuality(e.lowerChapter, term) +
                    3 * matchQuality(e.lowerText, term);
                // Sections that keep coming back to a term beat those that mention it once.
                score += s + Math.min(e.lowerText.split(term).length - 1, 8);
                return s > 0;
            });
            if (!found) {
                continue;
            }
            if (e.lowerTitle === phrase) {
                score += 100;
            } else if (terms.length > 1) {
                score += e.lowerTitle.includes(phrase) ? 40 : e.lowerText.includes(phrase) ? 15 : 0;
            }
            matches.push({ entry: e, score });
        }
        matches.sort((a, b) => b.score - a.score);
        return { terms, matches: matches.map((m) => m.entry) };
    };

    /** `text` as nodes, with every occurrence of a term in a <mark>. */
    const highlight = (text, terms) => {
        const escaped = [...terms]
            .sort((a, b) => b.length - a.length)
            .map((t) => t.replace(/[.*+?^${}()|[\]\\]/g, "\\$&"));
        // With one group, split() alternates between other text and matches.
        return text
            .split(new RegExp(`(${escaped.join("|")})`, "gi"))
            .map((part, i) => (i % 2 ? element("mark", { textContent: part }) : part));
    };

    const snippet = (e, terms) => {
        const phraseAt = e.lowerText.indexOf(terms.join(" "));
        const positions = terms.map((t) => e.lowerText.indexOf(t)).filter((at) => at !== -1);
        const at = phraseAt !== -1 ? phraseAt : positions.length ? Math.min(...positions) : 0;
        let start = Math.max(0, at - 50);
        if (start > 0) {
            const space = e.text.indexOf(" ", start);
            start = space !== -1 && space < at ? space + 1 : start;
        }
        let end = Math.min(e.text.length, start + 180);
        if (end < e.text.length) {
            const space = e.text.lastIndexOf(" ", end);
            end = space > at ? space : end;
        }
        return (start > 0 ? "… " : "") + e.text.slice(start, end) + (end < e.text.length ? " …" : "");
    };

    // --- search: the dialog -------------------------------------------------------------

    const kMaxResults = 40;
    const input = element("input", {
        id: "cx-search-input",
        type: "search",
        placeholder: "Search the book",
        autocomplete: "off",
        spellcheck: false,
    });
    for (const [name, value] of Object.entries({
        "aria-label": "Search the book",
        role: "combobox",
        "aria-expanded": "false",
        "aria-autocomplete": "list",
        "aria-controls": "cx-search-results",
    })) {
        input.setAttribute(name, value);
    }
    const results = element("div", { id: "cx-search-results" });
    results.setAttribute("role", "listbox");
    results.setAttribute("aria-label", "Search results");
    const status = element("div", { id: "cx-search-status" });
    status.setAttribute("role", "status");
    const close = element("button", { type: "button", id: "cx-search-close", textContent: "Close" });
    const dialog = element(
        "dialog",
        { id: "cx-search-dialog" },
        element("div", { id: "cx-search-head", innerHTML: kSearchIcon }, input, close),
        status,
        results,
    );
    dialog.setAttribute("aria-label", "Search");
    document.body.append(dialog);

    let selected = -1;
    const select = (at) => {
        const items = results.children;
        items[selected]?.setAttribute("aria-selected", "false");
        selected = items.length ? (at + items.length) % items.length : -1;
        if (selected === -1) {
            input.removeAttribute("aria-activedescendant");
            return;
        }
        items[selected].setAttribute("aria-selected", "true");
        items[selected].scrollIntoView({ block: "nearest" });
        input.setAttribute("aria-activedescendant", items[selected].id);
    };

    const resultLink = (e, i, terms) => {
        const link = element(
            "a",
            { id: `cx-result-${i}`, className: "cx-result", href: e.url, tabIndex: -1 },
            element("span", { className: "cx-result-title" }, ...highlight(e.title, terms)),
        );
        if (e.chapter !== e.title) {
            link.append(element("span", { className: "cx-result-chapter" }, ...highlight(e.chapter, terms)));
        }
        if (e.text) {
            link.append(element("span", { className: "cx-result-text" }, ...highlight(snippet(e, terms), terms)));
        }
        link.setAttribute("role", "option");
        link.setAttribute("aria-selected", "false");
        return link;
    };

    const update = async () => {
        const query = input.value;
        if (!indexPromise) {
            status.textContent = "Loading…";
        }
        const entries = await searchIndex();
        if (query !== input.value) {
            return; // typed on while the index was loading: that input's update shows the results
        }
        const { terms, matches } = findMatches(entries, query);
        const shown = matches.slice(0, kMaxResults);
        results.replaceChildren(...shown.map((e, i) => resultLink(e, i, terms)));
        results.scrollTop = 0;
        input.setAttribute("aria-expanded", String(shown.length > 0));
        selected = -1;
        select(0);
        const scope = fromDisk ? " Opened from disk, only headings are searched." : "";
        if (terms.length === 0) {
            status.textContent = scope.trim();
        } else if (matches.length === 0) {
            status.textContent = `No results for “${clean(query)}”.${scope}`;
        } else {
            const count = matches.length === 1 ? "1 result" : `${matches.length} results`;
            const limit = matches.length > shown.length ? `, the best ${shown.length} shown` : "";
            status.textContent = `${count}${limit}.${scope}`;
        }
    };

    const openSearch = () => {
        setOpen(false);
        if (!dialog.open) {
            dialog.showModal();
        }
        input.select();
        update();
    };
    input.addEventListener("input", update);
    input.addEventListener("keydown", (e) => {
        if (e.isComposing) {
            return;
        }
        if (e.key === "ArrowDown" || e.key === "ArrowUp") {
            e.preventDefault();
            select(selected + (e.key === "ArrowDown" ? 1 : -1));
        } else if (e.key === "Enter") {
            e.preventDefault();
            results.children[selected]?.click();
        } else if (e.key === "Escape") {
            // A search field's own Escape only clears it.
            e.preventDefault();
            dialog.close();
        }
    });
    close.addEventListener("click", () => dialog.close());
    dialog.addEventListener("click", (e) => {
        // The backdrop belongs to the dialog itself; a result may be on this very page.
        if (e.target === dialog || e.target.closest(".cx-result")) {
            dialog.close();
        }
    });

    const searchButton = element("button", {
        type: "button",
        id: "cx-search-button",
        innerHTML: `${kSearchIcon}<span>Search</span><kbd>/</kbd>`,
    });
    searchButton.addEventListener("click", () => openSearch());
    document.getElementById("titlearea")?.append(searchButton);
    document.addEventListener("keydown", (e) => {
        const typing = e.target.closest?.("input, textarea, select, [contenteditable]");
        const slash = e.key === "/" && !typing && !e.ctrlKey && !e.metaKey && !e.altKey;
        const ctrlK = e.key.toLowerCase() === "k" && (e.ctrlKey || e.metaKey) && !e.shiftKey && !e.altKey;
        if (slash || ctrlK) {
            e.preventDefault();
            openSearch();
        }
    });

    // --- the phone layout: a top bar, and the sidebar as a drawer ------------------------

    const menu = iconButton("cx-menu", "Chapters", icon('<path d="M4 6h16M4 12h16M4 18h16"/>'));
    menu.setAttribute("aria-controls", "side-nav");
    menu.setAttribute("aria-expanded", "false");
    const search = iconButton("cx-search", "Search", kSearchIcon);
    const title = element("a", {
        id: "cx-title",
        href: "index.html", // every page of the book is in one directory
        textContent: document.getElementById("projectname")?.textContent.trim() || document.title,
    });
    const scrim = element("div", { id: "cx-scrim" });
    document.body.prepend(element("div", { id: "cx-topbar" }, menu, title, search), scrim);

    const setOpen = (open) => {
        root.classList.toggle("cx-nav-open", open);
        menu.setAttribute("aria-expanded", String(open));
    };
    menu.addEventListener("click", () => setOpen(!root.classList.contains("cx-nav-open")));
    search.addEventListener("click", () => openSearch());
    scrim.addEventListener("click", () => setOpen(false));
    document.addEventListener("keydown", (e) => {
        if (e.key === "Escape" && root.classList.contains("cx-nav-open")) {
            setOpen(false);
            menu.focus();
        }
    });
    // A link to a section of the current page doesn't load a new page: close the drawer.
    sideNav.addEventListener("click", (e) => {
        if (e.target.closest("#nav-tree a[href]")) {
            setOpen(false);
        }
    });
    window.matchMedia("(min-width: 768px)").addEventListener("change", (e) => {
        if (e.matches) {
            setOpen(false);
        }
    });

    // --- collapsing the sidebar and the outline (wider screens) ---------------------------

    // Remembered for the other pages. Storage may be blocked; then it only lasts for this one.
    const readSetting = (key) => {
        try {
            return localStorage.getItem(key);
        } catch {
            return null;
        }
    };
    const writeSetting = (key, value) => {
        try {
            localStorage.setItem(key, value);
        } catch {
            // Nothing to do: the panel still collapses.
        }
    };
    const addCollapse = (panelId, name, dividerX) => {
        if (!document.getElementById(panelId)) {
            return; // a page without sections has no outline
        }
        const key = `cx-${name}-collapsed`;
        const b = iconButton(
            `cx-toggle-${name}`,
            "",
            icon(`<rect x="3" y="4" width="18" height="16" rx="2"/><path d="M${dividerX} 4v16"/>`),
        );
        b.classList.add("cx-toggle");
        b.setAttribute("aria-controls", panelId);
        const apply = (collapsed) => {
            root.classList.toggle(key, collapsed);
            const label = `${collapsed ? "Show" : "Hide"} the ${name}`;
            b.title = label;
            b.setAttribute("aria-label", label);
            b.setAttribute("aria-expanded", String(!collapsed));
        };
        b.addEventListener("click", () => {
            const collapsed = !root.classList.contains(key);
            apply(collapsed);
            writeSetting(key, collapsed ? "1" : "0");
        });
        apply(readSetting(key) === "1");
        document.body.append(b);
    };
    addCollapse("side-nav", "sidebar", 9);
    addCollapse("page-nav", "outline", 15);

    // --- the page ------------------------------------------------------------------------

    // After navtree.js, which copies the headings (with everything in them) into the outline.
    const addPermalinks = () => {
        for (const heading of document.querySelectorAll("div.contents .doxsection")) {
            const id = heading.querySelector("a.anchor")?.id;
            if (id) {
                const link = element("a", { className: "cx-permalink", href: `#${id}`, textContent: "#" });
                link.setAttribute("aria-label", `Link to “${clean(heading.textContent)}”`);
                heading.append(link);
            }
        }
    };

    const addPager = async () => {
        const all = await chapters();
        const page = location.pathname.split("/").pop() || "index.html";
        const at = all.findIndex((c) => c.url === page);
        const contents = document.querySelector("div.contents");
        if (at === -1 || !contents) {
            return;
        }
        const pager = element("nav", { id: "cx-pager" });
        pager.setAttribute("aria-label", "Chapters");
        for (const [chapter, rel, label] of [
            [all[at - 1], "prev", "Previous"],
            [all[at + 1], "next", "Next"],
        ]) {
            if (chapter) {
                const link = element("a", { href: chapter.url, rel, className: `cx-${rel}` });
                link.append(element("span", { textContent: label }), chapter.title);
                pager.append(link);
            }
        }
        contents.append(pager);
    };

    document.addEventListener("DOMContentLoaded", () => {
        addPermalinks();
        addPager();
    });
})();
