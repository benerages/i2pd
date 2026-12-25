# Torrents: neue Oberfläche, Login-Seite und Einstellungen

Stand: 24.12.2026, Grundlage: deb13u13. Vergleich mit I2PSnark (`i2p/i2p.i2p`, `858c7b2`).

## Absicht

- Die Torrent-Seite soll schöner und auf dem Handy gut bedienbar sein.
- Bitwarden soll mit ihr nie mehr ein Problem haben. Es hielt den Login für eine störende Seite, weil es sein Menü über jedes `<dialog>` heben wollte.
- Unter „Einstellungen“ soll es dasselbe geben wie in I2PSnark, ohne Bewertungen und Kommentare.

## Ziele

1. Kein `<dialog>`, kein `popover`-Attribut und kein `showModal()`/`showPopover()` mehr in der ausgelieferten Oberfläche.
2. Der Login ist eine eigene Seite, die nichts anderes enthält.
3. Alle unten genannten Einstellungen lassen sich im Browser ändern und überstehen einen Neustart.
4. Nach dem Update verhält sich i2pd gleich wie vorher, bis jemand etwas ändert.

## Nicht-Ziele

- Bewertungen, Kommentare und Autorname (Entscheid des Benutzers)
- I2CP-Host/Port: gibt es in I2PSnark nur ohne Router, i2pd ist selbst der Router
- Sprachauswahl: die Oberfläche bleibt englisch
- Torrents erstellen, Dateien priorisieren, RPC-Passwort im Browser ändern

## Das darf nicht passieren

- Das Update bremst Downloads, stoppt Torrents oder meldet Torrents bei zusätzlichen Trackern an.
- `tunnels.conf` wird von i2pd umgeschrieben.
- Transmission-Clients (Sonarr, Radarr, `transmission-remote`) funktionieren nicht mehr.

## Rahmenbedingungen

- Die strenge CSP bleibt: kein Inline-Code, kein `innerHTML`, keine fremden Quellen, kein Build-Schritt, kein Framework.
- Eine eigene Oberfläche in `<datadir>/torrents/web` hat weiterhin Vorrang und muss mit der bestehenden RPC weiter funktionieren.
- Verarbeitung im Torrent-Kern läuft im Service-Thread des Tunnels, Dateizugriffe im Disk-Thread.

## Ansätze

**Login und Fenster**
- *Eigene Login-Seite, Fenster als normale Seitenbereiche* (gewählt): Bitwarden prüft nach heutigem Code nur modale Dialoge und Popover. Ohne sie bricht seine Prüfung sofort ab.
- *Login als Bereich in derselben Seite*: weniger Umbau, aber die Tabelle aktualisiert sich darunter weiter und Bitwarden liest die Seite öfter ein.
- *Beim heutigen Stand bleiben*: Die Warnung ist unwahrscheinlich, aber nicht ausgeschlossen.

**Speicherort**
- *Eigene Datei je Tunnel* (gewählt): `tunnels.conf` bleibt unangetastet und liefert die Startwerte.
- *In `tunnels.conf` schreiben*: Die Datei gehört dem Paket und dem Benutzer. Kommentare gingen verloren, und der Dienst hat dort keine Schreibrechte.
- *Nur im Browser*: ginge nur für die Anzeige.

**Umfang**
- *Zwei Releases* (gewählt): zuerst Oberfläche und Vorhandenes, dann der Torrent-Kern.
- *Alles auf einmal*: Fehler in Limits oder Autostart wären schwer von Fehlern der Oberfläche zu trennen.

## Oberfläche

```
i2pd Torrents   ↓ 120 KB/s  ↑ 40 KB/s        [+ Add]  ⚙  Sign out
┌ All 12 ─ Downloading 3 ─ Seeding 8 ─ Stopped 1 ┐  [Search…]
│ debian-13.iso      ▓▓▓▓▓▓░░ 74 %   ↓ 80 KB/s   12 peers     │
└─────────────────────────────────────────────────┘
⚙ Files │ Bandwidth │ Trackers │ Tunnels │ Display │ Access
```

- **Hauptseite:** Kopfzeile mit Geschwindigkeit und den drei Aktionen, darunter Filter, Suche und Liste. Die Knöpfe für ausgewählte Torrents erscheinen erst bei einer Auswahl.
- **Handy:** Torrents als Karten statt Tabelle, kein seitliches Scrollen der Seite.
- **Hinzufügen und Löschen:** Bereiche innerhalb der Seite mit `role="dialog"` und `aria-modal`. Der Rest wird währenddessen `inert`, Escape schliesst, der Fokus geht danach zurück.
- **Einstellungen:** eigene Ansicht unter `#/settings/<Bereich>`, mit Speichern-Knopf pro Bereich. Ungespeicherte Änderungen werden vor dem Verlassen gemeldet. Fehler stehen beim betroffenen Feld.
- **Access:** der heutige „RPC / Pass“-Dialog (Adresse, CLI-Beispiel, Generator). Seine Felder bekommen `data-bwignore`.
- Alles, was die heutige Oberfläche kann, bleibt: Tastenkürzel, Kontextmenü, Drag & Drop, Details, Bitfeld, DHT-Hashes, Hell/Dunkel.

**Login:** `web/login.html` mit statischem Formular (Benutzername, Passwort, „Keep me signed in“). Die Hauptseite fragt zuerst `<rpc>/session` ab und zeigt bis dahin nichts an. Ohne gültige Sitzung oder bei 401 wechselt sie zu `login.html`. Nach dem Login geht es zurück zur zuletzt offenen Ansicht. Das Ziel ist auf die eigenen Ansichten beschränkt, keine freie URL. Bei `rpcauth = false` erscheint der Login nie.

**Grenze:** Unsere Seite kann die Warnung nach heutigem Bitwarden-Code nicht mehr auslösen. Künftige Änderungen von Bitwarden und ein zweiter Passwortmanager im selben Browser liegen ausserhalb.

## Einstellungen

Spalte „R“: Release 1 oder 2. „Sofort“: gilt ohne Neustart.

| Bereich | Einstellung | Startwert | Erlaubt | Sofort | R |
|---|---|---|---|---|---|
| Files | Data directory | `torrentsdir` | absoluter, vorhandener, beschreibbarer Ordner | nein | 1 |
| Files | Files readable by all | aus | an/aus | ja, für neue und bestehende Dateien | 2 |
| Files | Auto start torrents | an | an/aus | beim nächsten Start und für neue Torrents | 2 |
| Files | Startup delay | 0 min | 0–60 min | beim nächsten Start | 2 |
| Bandwidth | Total uploader limit | 0 = unbegrenzt | 0–999 Peers | ja | 2 |
| Bandwidth | Up limit | 0 = unbegrenzt | 0 oder ab 5 KB/s | ja | 2 |
| Bandwidth | Down limit | 0 = unbegrenzt | 0 oder ab 10 KB/s | ja | 2 |
| Trackers | Enable DHT | `dht` | an/aus | ja | 1 |
| Trackers | Use open trackers also | an, wenn `trackers` gesetzt ist, sonst aus | an/aus | ja | 1 |
| Trackers | Liste: Name, Website, Announce-URL | siehe unten | nur `.i2p`, `http` oder `udp` | ja | 1 |
| Trackers | Typ Standard/Open/Private | siehe unten | – | ja | Open/Standard 1, Private 2 |
| Tunnels | Inbound/outbound quantity | Wert aus `tunnels.conf`, sonst 5 | 1–10 | ja | 1 |
| Tunnels | Inbound/outbound length | Wert aus `tunnels.conf`, sonst 3 | 0–4 | ja | 1 |
| Tunnels | I2CP options | leer | `name=wert`, nur bekannte Namen | nein | 1 |
| Display | Theme | System | System/Light/Dark | ja | 1 |
| Display | Refresh time | 5 s | 2, 5, 10, 15, 30, 60 s, 2, 5, 10, 30 min, nie | ja | 1 |
| Display | Page size | 50 | 10–1000 | ja | 1 |
| Display | Smart sorting | aus | an/aus | ja | 1 |
| Display | Collapsible panels | an | an/aus | ja | 1 |

Release 1 zeigt nur Einstellungen, die auch wirken. Die Felder aus Release 2 fehlen bis dahin.

**Einzelheiten**
- **Data directory:** Bestehende Dateien werden nicht verschoben, die Oberfläche sagt das und zeigt „restart required“. Abgelehnt werden Ordner, die sich mit `<datadir>/torrents/web` überschneiden. Fehlt der Ordner beim Start, bleibt die Torrent-Liste leer und der Fehler erscheint in der Oberfläche; i2pd weicht nicht still auf den alten Ordner aus.
- **Auto start:** An heisst: Alle Torrents starten wie heute, ausser jemand hat sie von Hand gestoppt. Dieser Zustand überlebt neu einen Neustart; heute geht er verloren. Aus heisst: Beim Start und beim Hinzufügen bleibt alles gestoppt. Gespeichert werden zwei Werte (Start von i2pd, neue Torrents), der Schalter setzt beide.
- **Startup delay:** Torrents sind sofort sichtbar, starten aber erst nach der Frist. Ein Start von Hand geht jederzeit.
- **Files readable by all:** An setzt Dateien auf 0644 und Ordner auf 0755, nur innerhalb des Datenverzeichnisses. Aus entzieht diese Rechte den anderen wieder. Solange niemand die Einstellung anfasst, ändert i2pd keine Rechte. Übergeordnete Ordner bleiben unberührt; sind sie gesperrt, weist die Oberfläche darauf hin.
- **Limits:** gelten für alle Torrents des Tunnels zusammen, 1 KB = 1000 Byte, gemessen an den Nutzdaten der Blöcke. Ein Upload-Limit verzögert wartende Blöcke, ein Download-Limit neue Anfragen. Verbindungen werden deswegen nicht getrennt. Im Mittel über 30 s höchstens 10 % darüber.
- **Uploader limit:** Weitere Peers bleiben „choked“ und rücken nach, sobald ein Platz frei wird.
- **Tracker-Typen:** *Open* wird zusätzlich für alle nicht privaten Torrents genutzt, wenn „Use open trackers also“ an ist. *Standard* wird nur genutzt, wenn der Torrent ihn selbst nennt. *Private* (Release 2) schaltet für Torrents dieses Trackers DHT, Peer-Austausch und offene Tracker ab. Dasselbe gilt dann für Torrents mit `private`-Kennzeichen; das beachtet i2pd heute nicht.
- **Tracker-Liste beim ersten Start:** Tracker aus `tunnels.conf` als *Open*. Dazu die Liste von I2PSnark (Postman, DgTrack, InsulaOcculta) als *Standard*, damit nichts zusätzlich angemeldet wird. „Restore defaults“ stellt genau diesen Zustand her.
- **I2CP options:** Namen, die eigene Felder haben, und alle Schlüssel- und Zugangsoptionen (`i2cp.leaseSetPrivKey`, `i2cp.leaseSetClient.*`, `*.randomKey`) werden abgelehnt und nie angezeigt.
- **Geteilte Schlüssel:** Nutzt ein anderer Tunnel dieselben Schlüssel, sind die Tunnel-Einstellungen nur lesbar, mit Hinweis auf `tunnels.conf`. Schon gespeicherte Werte ruhen so lange. Sonst würden sich die Tunnel gegenseitig überschreiben.
- **Collapsible panels:** An heisst: Der Detailbereich und die Filterleiste lassen sich einklappen, der Browser merkt sich den Zustand. Aus heisst: immer offen. Die Bereiche aus I2PSnark (Torrent hinzufügen/erstellen) gibt es hier nicht auf der Hauptseite.
- **Tracker über einen Torrent oder Transmission hinzufügen (`trackerAdd`):** gilt wie heute für alle Torrents, wird neu als *Open* in der Liste gespeichert. Der Knopf heisst entsprechend „Add tracker for all torrents“. Hat noch niemand „Use open trackers also“ geändert, wird es dabei eingeschaltet, damit der Tracker wie heute sofort wirkt. Wurde es bewusst ausgeschaltet, bleibt es aus.

## Speichern und Schnittstelle

- **Datei:** `<datadir>/torrents-settings/<Tunnelname>.json`, Rechte 0600, Name für das Dateisystem bereinigt und eindeutig. Geschrieben wird in eine temporäre Datei, dann umbenannt.
- Sie enthält eine Versionsnummer und nur geänderte Werte. Reihenfolge: Datei vor `tunnels.conf` vor Standardwert.
- Eine kaputte Datei verhindert den Start nicht: i2pd meldet sie im Log und in der Oberfläche, lässt sie liegen und nutzt `tunnels.conf`. Beim nächsten Speichern wird sie als `.bad` aufgehoben. Ungültige Einzelwerte werden übersprungen.
- **RPC:** zwei neue Methoden, `i2pd-settings-get` und `i2pd-settings-set`. `get` liefert Werte, Herkunft (Datei, `tunnels.conf`, Standard) und „restart required“. `set` prüft alles zuerst und übernimmt entweder alles oder nichts; Fehler kommen je Feld zurück. `null` setzt einen Wert zurück.
- `i2pd-settings-set` geht nur mit gültiger Anmeldung oder, bei `rpcauth = false`, nur aus der Weboberfläche (Header `X-Requested-With: i2pd-web`). Das Datenverzeichnis lässt sich ohne `rpcauth` gar nicht ändern.
- **Transmission:** `session-get` meldet die echten Werte für DHT, Ordner, Limits und Autostart. `session-set` nimmt `dht-enabled` wie heute an und speichert es; ab Release 2 auch die Limits und `start-added-torrents`. Letzteres ändert nur den Wert für neue Torrents, nie den Start von i2pd. Ein ausdrückliches `paused` in `torrent-add` geht vor. `download-dir` wird dort weiterhin ignoriert.
- Anzeige-Einstellungen liegen ebenfalls auf dem Server, damit jeder Browser gleich aussieht. Das Theme wird zusätzlich im Browser gemerkt, damit die Seite nicht aufblitzt. Auf der Login-Seite gilt nur dieser gemerkte Wert.

## Prüfung

- C++: Unit-Tests für Laden, Speichern, kaputte Datei, Grenzwerte, Tracker-Typen, Limits, Autostart.
- Oberfläche: Browser-Tests mit Playwright unter `tests/web`, neu im Repo, eigener CI-Job. Sie prüfen auch, dass kein `dialog` und kein `popover` vorkommt, auch nicht nach Klick durch alle Ansichten.
- Darstellung hell und dunkel, bei 360, 768 und 1440 px Breite.
- Von Hand vor dem Release: Login mit der echten Bitwarden-Erweiterung (Benutzer) und ein Lauf im echten I2P-Netz.
- Vor der Veröffentlichung bekommt der Benutzer Screenshots.

## Releases

1. **deb13u14:** Oberfläche, Login-Seite, Speicherung, Einstellungen mit R = 1
2. **deb13u15:** Einstellungen mit R = 2

Jeder Release bekommt einen eigenen Plan und PR im Fork. Upstream-Commits werden getrennt integriert.

## Meine Festlegungen

- Limits und Startverzögerung sind anfangs aus, I2PSnark hat 25/200 KB/s und 3 min.
- Von Hand gestoppte Torrents bleiben nach einem Neustart gestoppt.
- Aktualisierung bleibt bei 5 s, I2PSnark hat 15 s.
- Offene Tracker aus der I2PSnark-Liste sind anfangs nicht aktiv.
- Bei geteilten Schlüsseln sind die Tunnel-Einstellungen nur lesbar.
- Über `trackerAdd` hinzugefügte Tracker werden als *Open* gespeichert.
- „Collapsible panels“ gilt für Detailbereich und Filterleiste.
- Gegenüber dem Vorschlag brauchen neben dem Ordner auch die freien I2CP-Optionen einen Neustart.

## Dem Umsetzer überlassen

Farben, Schrift und Abstände, Aufteilung der JavaScript-Dateien, das Verfahren für die Limits und wie der Stopp-Zustand gespeichert wird.
