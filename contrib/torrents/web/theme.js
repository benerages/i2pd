// Runs before the stylesheet renders: applies the saved or system theme without a light/dark flash
(() => {
    "use strict";
    let theme = null;
    try { theme = localStorage.getItem("i2pd_torrents_theme"); } catch (_) { /* storage disabled */ }
    if (theme !== "light" && theme !== "dark")
        theme = window.matchMedia?.("(prefers-color-scheme: light)")?.matches ? "light" : "dark";
    document.documentElement.dataset.theme = theme;
})();
