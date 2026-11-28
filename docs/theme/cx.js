// The cx book's phone layout: a top bar whose buttons open Doxygen's sidebar (the
// chapters and the search box) as a drawer. cx.css shows the bar and turns the sidebar
// into a drawer only on narrow screens; on wider ones this script changes nothing.
// Loaded at the end of every page by docs/theme/footer.html.
(() => {
    const root = document.documentElement;
    const sideNav = document.getElementById("side-nav");
    if (!sideNav) {
        return;
    }
    const icon = (path) =>
        `<svg viewBox="0 0 24 24" width="22" height="22" aria-hidden="true" fill="none" stroke="currentColor" ` +
        `stroke-width="2" stroke-linecap="round" stroke-linejoin="round">${path}</svg>`;
    const button = (id, label, path) => {
        const b = document.createElement("button");
        b.type = "button";
        b.id = id;
        b.className = "cx-icon-button";
        b.setAttribute("aria-label", label);
        b.setAttribute("aria-controls", "side-nav");
        b.setAttribute("aria-expanded", "false");
        b.innerHTML = icon(path);
        return b;
    };

    const menu = button("cx-menu", "Chapters", '<path d="M4 6h16M4 12h16M4 18h16"/>');
    const search = button("cx-search", "Search", '<circle cx="11" cy="11" r="7"/><path d="m20 20-3.5-3.5"/>');
    const title = document.createElement("a");
    title.id = "cx-title";
    title.href = "index.html"; // every page of the book is in one directory
    title.textContent = document.getElementById("projectname")?.textContent.trim() || document.title;
    const bar = document.createElement("div");
    bar.id = "cx-topbar";
    bar.append(menu, title, search);
    const scrim = document.createElement("div");
    scrim.id = "cx-scrim";
    document.body.prepend(bar, scrim);

    const setOpen = (open) => {
        root.classList.toggle("cx-nav-open", open);
        for (const b of [menu, search]) {
            b.setAttribute("aria-expanded", String(open));
        }
    };
    menu.addEventListener("click", () => setOpen(!root.classList.contains("cx-nav-open")));
    search.addEventListener("click", () => {
        setOpen(true);
        document.getElementById("MSearchField")?.focus();
    });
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
    // Search results open over the page, so the drawer gets out of their way.
    document.getElementById("MSearchField")?.addEventListener("keydown", (e) => {
        if (e.key === "Enter") {
            setOpen(false);
        }
    });
    window.matchMedia("(min-width: 768px)").addEventListener("change", (e) => {
        if (e.matches) {
            setOpen(false);
        }
    });
})();
