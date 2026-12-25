(() => {
    "use strict";
    const $ = id => document.getElementById(id);
    const notices = { expired: "Your session has expired. Sign in again.", "signed-out": "You are signed out." };

    function showError(text) {
        $("login-error").textContent = text;
        $("login-error").hidden = !text;
    }

    const notice = notices[util.auth.takeReason()];
    if (notice) {
        $("login-notice").textContent = notice;
        $("login-notice").hidden = false;
    }

    // nothing to sign in to, or signed in already
    util.auth.status().then(st => {
        if (!st.authRequired || st.authenticated) util.auth.toView();
    }).catch(() => {});

    $("login-form").addEventListener("submit", async ev => {
        ev.preventDefault();
        showError("");
        $("login-submit").disabled = true;
        try {
            await util.auth.login($("login-username").value, $("login-password").value, $("login-remember").checked);
            const st = await util.auth.status();
            if (st.authRequired && !st.authenticated)
                showError("Your browser didn't keep the sign-in cookie. Allow cookies for this page and try again.");
            else
                util.auth.toView();
        } catch (err) {
            showError(err.status === 401 ? "Wrong username or password."
                : err.status === 429 ? "Too many failed attempts. Try again in a few minutes."
                    : `Can't reach i2pd: ${err.message}`);
        } finally {
            $("login-submit").disabled = false;
        }
    });
})();
