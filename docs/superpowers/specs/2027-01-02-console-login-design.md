# deb13u19: sign-in page for the web console, upstream sync, backlog

## Why
The web console (port 7070) uses HTTP Basic auth. Browsers show their own dialog for it, which password
managers such as Bitwarden fill badly or not at all. The torrents UI has a real sign-in page already.

## Goals
- a sign-in page with a plain HTML form (`username` / `current-password`), works without JavaScript
- "Keep me signed in for 30 days", "Sign out", back to the page that was asked for
- an open page whose session ended goes to the sign-in page instead of showing old values
- `curl -u` and other clients with an `Authorization` header work as before, no page without `http.auth`
- upstream `f63e34c0` and the backlog issues 13 to 17

## Not a goal
One sign-in for console and torrents, sessions that survive a restart, other user accounts.

## Approaches
1. **Form and session cookie, rendered by the console itself (chosen).** No JavaScript needed, one place for checks.
2. The torrents way (static page, `fetch`). Needs JavaScript, and a second set of files for the console.
3. Keep Basic auth and only document Bitwarden settings. Doesn't solve it.

## Behaviour
| Request without valid sign-in | Answer |
|---|---|
| browser page (`Accept: text/html`) | 303 to `?page=login&next=<own query>` |
| script of the console (`X-Requested-With: i2pd-web`) | 401 without challenge, so no browser dialog |
| anything else, or a wrong `Authorization` header | 401 with Basic challenge |
| `console.css`, `console.js` | served, they contain nothing private |

- `next` is a query string made of `[A-Za-z0-9_=&%.~-]` starting with `page=`. It is always appended to `http.webroot`, so it can't lead elsewhere.
- Cookie `i2pd_console`: 256 random bits, `HttpOnly`, `SameSite=Strict`, `Path=<webroot>`, `Secure` behind an HTTPS proxy. Only its SHA-256 is kept, in memory, at most 256, for 24 hours or 30 days.
- The lockout (10 wrong passwords, 5 minutes) is shared by form and header. Who is signed in already is not locked out.
- The host check comes before the sign-in, so a rebound DNS name doesn't get a form.
- Commands keep their single-use CSRF token.

## Backlog
- **13** at most 1024 saved packets per destination, dropped ones only in the debug log, freed on stop
- **14** every acceptor goes on one second after an error, `LimitNOFILE=65536`
- **15** AppArmor named in the message and README, profile loaded at installation (`dh_apparmor`)
- **16** lookups of destinations take the lock, destinations stop outside of it, acceptor of streams protected
- **17** start and cancel of a graceful shutdown lead to the main page, countdown is live, and the end is announced
- `udpforward` of upstream: works after reload, sockets without an answer are closed, callbacks don't outlive the tunnel
