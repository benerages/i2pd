// Runs before the stylesheet renders: applies the remembered theme without a light/dark flash
(() => {
    "use strict";
    const KEY = "i2pd_torrents_theme";
    const light = window.matchMedia("(prefers-color-scheme: light)");
    let saved = "system";
    try { saved = localStorage.getItem(KEY) || saved; } catch (_) { /* storage disabled */ }

    function render() {
        document.documentElement.dataset.theme = saved === "light" || saved === "dark" ? saved : light.matches ? "light" : "dark";
        window.dispatchEvent(new Event("i2pd-theme"));
    }

    light.addEventListener("change", render);
    render();

    window.theme = {
        get saved() { return saved === "light" || saved === "dark" ? saved : "system"; },
        apply(name) {
            saved = name;
            try { localStorage.setItem(KEY, name); } catch (_) { /* storage disabled */ }
            render();
        }
    };
})();
