# Plan: Webclient für OpenSpeak

Stand: 20.12.2026, Version 0.1.17. Es ist noch nichts davon gebaut. Die Aussagen über Server und
Protokoll sind im Code geprüft, die über das Verhalten der Browser müssen sich in Schritt 1
bestätigen.

## Ziel

Sprechen, Hören und Schreiben im Browser, ohne etwas zu installieren. Der Webclient läuft als
eigener Docker-Container neben dem Server und lässt sich weglassen, aktualisieren und neu starten,
ohne den Server anzufassen.

**Version 1** umfasst Sprache und Chat (Schritte 1 bis 3). Bildschirme, Webcams und Dateien folgen
in eigenen Versionen (Schritte 4 und 5).

Nicht geplant sind die Verwaltung (bleibt unter `/admin` am Server) und ein Webclient, der sich mit
beliebigen Servern verbindet: Ein Container gehört zu genau einem Server.

## Aufbau

```
Browser ──HTTPS + WSS──> openspeak-webclient (neu, TCP 9873) ──WSS──> openspeak-server (TCP 9870)
   └──────────── Sprache und Video, DTLS-SRTP, direkt per UDP 9871 ────────────┘
```

Der Container hat zwei Aufgaben: die Seite ausliefern und `/ws` an den Server weiterreichen. Sprache
und Video gehen direkt vom Browser zum Server und werden durch ihn nicht verzögert. UDP 9871 muss
für die Browser also erreichbar sein, wie heute schon für den Windows-Client.

### Warum `/ws` weitergereicht wird

Server haben meist ein selbst erstelltes Zertifikat. Auf einer Seite kann man die Warnung des
Browsers bestätigen. Eine WebSocket-Verbindung von dort zu einem anderen Port mit einem unbekannten
Zertifikat scheitert dagegen ohne Nachfrage. Kommen Seite und `/ws` von derselben Adresse, reicht
eine Bestätigung.

### Das Programm im Container

Ein kleines Rust-Programm im Workspace `server/`, Arbeitsname `openspeak-webclient`:

- **Eigenes Zertifikat**, beim ersten Start erstellt und in einem Volume aufbewahrt. Der Code dafür
  steht in `server/crates/server/src/tls.rs` und wird gemeinsam genutzt. Alternativ ein Zertifikat
  einer Zertifizierungsstelle über Dateien.
- **Prüfung des Servers** anhand seines öffentlichen Schlüssels, wie bei allen anderen Clients. Er
  wird eingestellt oder beim ersten Verbinden gemerkt. Ein geänderter Schlüssel wird abgelehnt.
- **Festes Ziel**: Die Adresse des Servers kommt nur aus der Einstellung, nie aus der Anfrage.
- **Prüfung von `Origin`** bei `/ws`, damit keine fremde Seite den Container benutzt.
- **`X-Forwarded-For`** wird mit der echten Adresse neu gesetzt, nicht übernommen.
- Strenge `Content-Security-Policy`, kein Laden von fremden Adressen.

Caddy oder nginx wären weniger eigener Code. Caddys selbst erstellte Zertifikate laufen aber nach
Stunden ab, sodass der Browser immer wieder warnen würde, und beide prüfen den Server nicht anhand
seines Schlüssels.

### Die Oberfläche

React, TypeScript und Vite wie in `web/`, aber als eigenes Projekt `webclient/`. Sie hat keinen Code
der Verwaltung und läuft unter einer anderen Adresse als diese, kommt also nicht an deren Logins.

### Compose

```yaml
  webclient:
    image: ghcr.io/bonkersger/openspeak-webclient:<Version>
    profiles: [webclient]
    restart: unless-stopped
    depends_on: [server]
    ports:
      - "9873:9873/tcp"
    environment:
      OPENSPEAK_SERVER: server:9870
      # OPENSPEAK_SERVER_KEY: <Schlüssel aus dem Link des Servers>
    volumes:
      - webclient:/data
```

Dazu kommt ein Netzwerk mit fester Adresse für den Container, siehe unten. Gestartet wird mit
`docker compose --profile webclient up -d`.

## Änderungen am Server

1. **Nummern der Formate (Payload Types).** `server/crates/media/src/engine.rs` nimmt Opus nur unter
   Nummer 111 an und sendet auch so. Chrome verwendet 111, Firefox meist 109 und bliebe damit stumm.
   Bei Video gilt dasselbe für VP9 (98) und H.264 (102). Der Server muss sich die ausgehandelten
   Nummern je Verbindung merken und beim Weiterleiten umsetzen. Für vorhandene Clients ändert sich
   nichts.
2. **Echte Adressen.** `--trusted-proxy` gibt es schon, es nimmt genau eine IP-Adresse. Der Container
   bekommt deshalb eine feste. Ohne das träfen Sperren, Login-Limits und das Limit für neue Profile
   alle Webnutzer gemeinsam. Wer schon einen Reverse-Proxy davor hat, braucht eine Liste von
   Adressen; das ist eine kleine Erweiterung.

## Anmeldung

Der Browser erzeugt ein Profil wie der Windows-Client. Ein Konto ist nicht nötig.

- Schlüssel, Ableitung je Server und Signatur wie in [protocol.md](protocol.md#profiles)
  beschrieben, mit der Kryptografie des Browsers (Ed25519, HMAC-SHA-256). Sehr alte Browser können
  kein Ed25519 und bekommen einen Hinweis.
- **Import** eines aus dem Windows-Client exportierten Profils. Damit bleiben Rechte und Gruppen
  erhalten.
- **Export**, denn wer die Browserdaten löscht, verliert sonst das Profil.
- Das Serverpasswort wird abgefragt, wenn der Server eines hat.

## Sprache im Browser

- **Verbindung:** Der Server nimmt je Verbindung nur ein Angebot an. Alle Hörplätze und das Mikrofon
  werden deshalb gleich zu Beginn ausgehandelt, auch wenn jemand nur zuhören will.
- **Wer spricht:** Welcher Hörplatz gerade wem gehört, steht als CSRC in den Paketen. Der Browser
  liefert das über `getContributingSources()`. Daran hängen Sprecheranzeige und Lautstärke je
  Person.
- **Sprechpausen:** Andere Clients erkennen Sprechende daran, dass Pakete ankommen, und Browser
  senden auch bei Stille weiter. Der Webclient muss das Senden deshalb selbst anhalten. Kandidat ist
  ein Encoded Transform, der Pakete in Pausen verwirft, ersatzweise das Abschalten des Senders.
- **Echo, Rauschen, Pegel:** übernimmt der Browser.

## Schritte

### 1. Machbarkeit

Eine minimale Seite ohne Gestaltung: anmelden, Channel betreten, sprechen, hören. Dazu die
Payload Types im Server.

Fertig, wenn:

- Chrome, Edge und Firefox in beide Richtungen mit dem Windows-Client sprechen
- in Sprechpausen keine Pakete gesendet werden
- mehrere Sprechende richtig zugeordnet sind
- das Mikrofon auch mit selbst erstelltem Zertifikat funktioniert

Erst danach wird die Oberfläche gebaut. Scheitert einer der Punkte, wird der Plan angepasst.

### 2. Oberfläche

- Channelbaum mit Icons, Gruppen-Icons und Admin-Schild
- Sprecheranzeige, Lautstärke je Person
- Mikrofon und Ton stummschalten, Sprachaktivierung, Push-to-Talk
- Auswahl von Mikrofon und Lautsprecher, soweit der Browser das erlaubt
- Chat im Channel und zwischen zwei Personen
- automatisches Wiederverbinden, aber nicht nach Kick oder Bann
- Deutsch und Englisch

### 3. Container

- Programm, Dockerfile und Compose-Profil wie oben
- CI: bauen, starten, zwei Browser mit künstlichem Mikrofon gegen einen echten Server
- Veröffentlichung des Images mit jedem Versions-Tag, gleiche Nummer wie der Server
- Anleitung in der README, Installation auf dem Testserver

Das ist Version 1.

### 4. Zuschauen

Geteilte Bildschirme und Webcams ansehen, mit Ton und Bild im Bild.

### 5. Senden

Eigene Webcam, eigener Bildschirm und Dateien. Danach eine Ansicht für Handys und Moderation per
Menü.

## Risiken und Grenzen

| Thema | Folge | Umgang |
|---|---|---|
| Browser senden bei Stille | Webnutzer gelten dauernd als sprechend und belegen Hörplätze | in Schritt 1 klären |
| Mikrofon nur über HTTPS | ohne bestätigtes Zertifikat kein Sprechen | Anleitung; für Safari und iPhone ein echtes Zertifikat empfehlen |
| Push-to-Talk | geht nur, solange der Tab im Vordergrund ist | Hinweis; sonst Sprachaktivierung |
| Flüstern | Browser können das nötige CSRC nicht setzen: hören ja, senden nein | später über eine Protokolländerung |
| Browser ohne passendes H.264 | der Teilende muss für alle auf VP9 umstellen, was seinen Prozessor belastet | in Schritt 4 testen und anzeigen |
| Bildschirm aus dem Browser | Browser verpacken VP9 anders, als unser Protokoll es vorschreibt | unsicherster Teil, deshalb zuletzt |
| Abwesenheit | der Browser sieht nur den eigenen Tab | in Version 1 nur von Hand |

## Offene Entscheidungen

| Frage | Vorschlag |
|---|---|
| Port | 9873 |
| Umfang von Version 1 | Sprache und Chat |
| Anmeldung | Browserprofil mit Import und Export; Login mit Konto später |
| Standardmäßig an? | nein, nur mit dem Compose-Profil `webclient` |
