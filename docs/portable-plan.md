# Plan: Portable Version des Windows-Clients

Stand: 21.12.2026, Version 0.1.21. Es ist noch nichts davon gebaut. Was über den heutigen Client
gesagt wird, ist im Code geprüft. Welche Spuren Windows und Qt selbst hinterlassen, muss Schritt 0
erst messen.

## Ziel

OpenSpeak aus einem Ordner starten, etwa von einem USB-Stick oder aus einem entpackten ZIP, ohne
Installation und ohne Administratorrechte. Einstellungen, gespeicherte Server und das Profil liegen
in diesem Ordner und kommen mit auf einen anderen Rechner. Auf dem Rechner selbst schreibt OpenSpeak
nichts in die Registry und nichts nach `%APPDATA%` oder `%LOCALAPPDATA%`.

Gedacht für LAN-Partys mit fremden Rechnern, für Rechner ohne Administratorrechte und für Leute, die
erst ausprobieren wollen.

Nicht geplant: eine portable Version für Linux (der Linux-Client ruht) und ein zweites Programm.
Es bleibt dieselbe `openspeak.exe`, sie erkennt nur, dass sie portabel läuft.

## Was der Client heute wo ablegt

| Was | Heute | Portabel |
|---|---|---|
| Alle Einstellungen, Serverliste, vertraute Zertifikate, Fenstergröße, Lautstärken | `QSettings{}` → Registry `HKCU\Software\OpenSpeak` | `data\settings.ini` |
| Profil (geheimer Schlüssel) | in den Einstellungen, mit DPAPI an den Windows-Benutzer gebunden (`profile_store.cpp`) | siehe „Das Profil“ |
| Logs, Absturz- und Hänger-Dumps | `%LOCALAPPDATA%\OpenSpeak\logs` (`log_file.cpp`) | `data\logs` |
| Heruntergeladene Updates | `%TEMP%\OpenSpeak` (`updates.cpp`) | `data\updates` |
| Empfangene Dateien | Ordner „Downloads“ des Benutzers (`chat.cpp`) | unverändert, siehe offene Fragen |
| Links `openspeak://` | Registry, vom Installer | nicht angemeldet |
| Firewall-Regel | vom Installer, nur „für alle Benutzer“ | keine |
| Richtlinie `NoUpdateCheck` | wird nur gelesen | wird weiter gelesen (Lesen hinterlässt nichts) |

Gut ist: Alle Einstellungen gehen über `QSettings` mit Organisation und Name aus `main.cpp`. Stellt
man vor dem ersten Zugriff das Format auf INI und den Pfad auf den Ordner um, schreiben alle Stellen
dorthin, ohne dass man sie einzeln ändern muss.

## Woran der Client erkennt, dass er portabel läuft

Liegt neben `openspeak.exe` eine Datei `portable.txt`, läuft er portabel. Das ZIP bringt sie mit;
in ihr steht in zwei Sätzen, was sie bewirkt. Wer sie löscht, hat wieder einen normalen Client.

Daten liegen in `data\` neben dem Programm:

```
OpenSpeak\
  openspeak.exe, Qt6*.dll, Plugins, C++-Laufzeit, Lizenzen
  portable.txt
  data\
    settings.ini
    logs\
    updates\
```

Ist der Ordner nicht beschreibbar (schreibgeschützter Stick, unter `C:\Program Files` entpackt),
meldet OpenSpeak das beim Start und beendet sich. Es weicht nicht still in die Registry aus, denn dann
blieben doch Spuren und die Einstellungen wären beim nächsten Rechner weg.

Die Erkennung muss in `main()` vor `applyScale()` laufen, weil das schon `QSettings` liest. Zu
diesem Zeitpunkt gibt es noch keine `QApplication` und damit kein `applicationDirPath()`: Den Ordner
liefert `GetModuleFileNameW`.

## Das Profil

Heute ist der geheime Schlüssel mit DPAPI verschlüsselt. Das lässt sich nur unter demselben
Windows-Benutzer auf demselben Rechner wieder öffnen. Auf einem anderen Rechner wäre das Profil
unlesbar, und OpenSpeak legt heute in dem Fall still ein neues an. Das darf portabel nicht passieren,
sonst kennt der Server einen nicht mehr und Rechte als Admin sind weg.

Portabel wird der Schlüssel deshalb so gespeichert wie beim Export (`exportProfile`, mit Passwort),
nur in `settings.ini` statt in einer eigenen Datei:

- Beim ersten Start wählt man ein Passwort. Es darf leer bleiben; dann sagt OpenSpeak deutlich, dass
  jeder, der den Stick hat, als man selbst auftreten kann.
- Mit Passwort fragt OpenSpeak bei jedem Start danach. „Falsches Passwort“ führt nie zu einem neuen
  Profil.
- Im ersten Start werden drei Wege angeboten: neues Profil, Profil aus einer `.ospprofile`-Datei
  importieren (gibt es schon), oder das Profil des installierten OpenSpeak auf diesem Rechner
  übernehmen, wenn eines da ist (DPAPI ist hier lesbar). Beim Übernehmen können auch Serverliste und
  Einstellungen mitkommen; die Registry wird dabei nur gelesen.
- Das Passwort lässt sich in den Einstellungen ändern oder entfernen.

## Was sonst anders ist

- **Links `openspeak://`** öffnen weiter das installierte OpenSpeak, falls es eines gibt, sonst
  nichts. Der Name des lokalen Sockets für Links (`linkServerName()`) bekommt portabel einen Teil aus
  dem Pfad, damit eine portable und eine installierte Kopie sich nicht gegenseitig Links abnehmen.
- **Firewall:** Ohne Regel fragt Windows beim ersten Empfang über UDP nach. Ohne Administratorrechte
  bleibt eingehender Verkehr dann meist gesperrt. Sprache geht trotzdem, weil der Client die
  Verbindung zum Server selbst aufbaut. Direkte Dateiübertragung im LAN fällt dann auf den TURN-Weg
  zurück. Das kommt in die Hilfe und als Hinweis in die Verbindungsanzeige, wenn es auftritt.
- **Einstellungsdialog** zeigt „Portabel, Daten in …“ mit einem Knopf, der den Ordner öffnet.
- **Entfernen** heißt: Ordner löschen. Es gibt kein Deinstallationsprogramm.
- **Langsame Sticks:** Das Log schreibt ungepuffert. Das ist gewollt (damit bei Abstürzen nichts
  fehlt) und auf Sticks kein Problem, solange die Logs nicht wachsen; die bestehende Größengrenze
  bleibt.

Ehrlich gesagt: Windows selbst merkt sich ein paar Dinge über jedes gestartete Programm, etwa in der
Liste der Programme mit Mikrofonzugriff, im Prefetch und, falls man zustimmt, in der Firewall. Das
kann OpenSpeak nicht verhindern. Das Versprechen lautet deshalb „OpenSpeak schreibt nichts außerhalb
seines Ordners“, nicht „keine Spuren“.

## Updates

Heute lädt der Client `OpenSpeak-Setup-x.y.z.exe` und startet es. Portabel passt das nicht: Der
Installer würde nach `Program Files` oder `%LOCALAPPDATA%` installieren.

Stattdessen gibt es im Release ein zweites Paket `OpenSpeak-Portable-x.y.z.zip`. `parseRelease`
nimmt portabel dieses statt des Installers, mit derselben SHA-256-Prüfung über das `digest` von
GitHub.

Einspielen beim Beenden (wie die Einstellung „beim Beenden installieren“ heute):

1. ZIP nach `data\updates` laden und prüfen.
2. In `data\updates\neu` entpacken. Das ZIP enthält eine Liste seiner Dateien (`files.txt`).
3. Jede Datei der alten Liste in `*.old` umbenennen. Windows erlaubt das auch für das laufende
   Programm und geladene DLLs. Dann die neuen Dateien hineinschieben. Dateien, die nur in der alten
   Liste stehen, fallen weg. `data\` wird nie angefasst.
4. Geht ein Schritt schief, werden die `*.old` zurückbenannt, und das Log sagt warum.
5. Neu starten; der neue Client löscht beim Start übrig gebliebene `*.old`.

Die Mindestversion und das Überspringen einer Version gelten wie beim installierten Client.

## Bau und CI

- Das Zusammenstellen der Dateien (Programm, `windeployqt`, C++-Laufzeit, Lizenzen) steht heute in
  `scripts/build-installer.ps1`. Es wandert in ein eigenes Skript, das Installer und ZIP gemeinsam
  nutzen, damit beide immer dieselben Dateien enthalten.
- `scripts/build-portable.ps1` legt `portable.txt` und `files.txt` dazu und packt
  `client\build\portable\OpenSpeak-Portable-x.y.z.zip`.
- `scripts/test-portable.ps1` entpackt das ZIP in einen leeren Ordner, startet `--version`, dann
  einen Lauf, der Einstellungen schreibt und sich beendet, und prüft: `data\settings.ini` ist da,
  `HKCU\Software\OpenSpeak` und `%LOCALAPPDATA%\OpenSpeak` sind nicht entstanden. Dafür braucht der
  Client einen kleinen Testschalter, wie `--test-crash` heute.
- `client.yml` baut und testet das ZIP, lädt es mit dem Installer hoch und hängt es an das Release.

## Schritte

**Schritt 0: Messen.** Mit Process Monitor einmal alle Schreibzugriffe des heutigen Clients
aufzeichnen (Start, Verbinden, Bildschirm teilen, Webcam, Datei senden, Beenden). Ergebnis: eine
Liste, ob es außer den oben genannten Stellen noch welche gibt, zum Beispiel Caches von Qt.

**Schritt 1: Portabler Modus.** Erkennung, INI-Einstellungen, Logs und Dumps, Update-Ordner,
Schreibtest, Name des Link-Sockets, Anzeige im Einstellungsdialog. Unit-Tests für die Erkennung und
die Pfade. Das Profil bleibt in diesem Schritt noch per DPAPI, also nur auf einem Rechner nutzbar.

**Schritt 2: Profil zum Mitnehmen.** Speichern mit Passwort, Frage beim Start, Passwort ändern,
Übernehmen vom installierten OpenSpeak. Test: Ordner auf einen zweiten Rechner oder Windows-Benutzer
kopieren, dort startet dasselbe Profil.

**Schritt 3: Paket und CI.** Gemeinsames Sammelskript, `build-portable.ps1`, `test-portable.ps1`,
ZIP im Release, kurzer Abschnitt im README und in `docs/testing-windows.md`. Danach ist eine erste
portable Version veröffentlicht, noch ohne Selbst-Update (der Client verweist dann nur auf die
Release-Seite).

**Schritt 4: Updates.** Auswahl des ZIPs in `parseRelease`, Einspielen beim Beenden mit Rückfall,
Aufräumen der `*.old`. Test: 0.x.y portabel starten, auf eine lokal bereitgestellte neuere Version
aktualisieren (`OPENSPEAK_UPDATE_URL` gibt es dafür schon), einmal mit absichtlich gesperrter Datei.

Jeder Schritt ist für sich nutzbar und wird einzeln freigegeben.

## Offene Fragen

1. **Profil:** Passwort freiwillig (Vorschlag), immer Pflicht, oder gar keines?
2. **Empfangene Dateien:** in den „Downloads“ des Rechners (Vorschlag, schneller und meist
   gewünscht) oder in einen Ordner auf dem Stick?
3. **Updates:** reicht für die erste portable Version der Hinweis auf die Release-Seite (Schritte 1
   bis 3), und Schritt 4 kommt später?
4. **Links `openspeak://`:** weglassen (Vorschlag), oder ein Knopf „Links mit dieser Kopie öffnen“,
   der bewusst einen Eintrag in `HKCU` anlegt und beim Klick auf „entfernen“ wieder löscht?
