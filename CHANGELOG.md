# Was ist neu in OpenSpeak

Jede Version steht hier mit ein paar Zeilen für alle, die OpenSpeak benutzen. Der Client
zeigt den Abschnitt seiner neuen Version unter „Was ist neu?“ an.

## Unveröffentlicht

- **Admins erkennen:** Wer Administrator ist, trägt jetzt im Channelbaum und in der Weboberfläche ein
  kleines goldenes Schild neben dem Namen. Server und Client brauchen dafür die neue Version.
- **Icons für Gruppen:** Gruppen können ein eigenes Bild bekommen, das neben den Namen ihrer
  Mitglieder steht. Klicke in der Weboberfläche unter „Gruppen“ auf „Icon“; suchen, hochladen und
  einfügen geht wie bei Channels. Hat die Admin-Gruppe ein eigenes Bild, ersetzt es das Schild.
- **Sicherheit:** Nach fünf falschen Codes aus der Authenticator-App ist die Anmeldung für das
  Konto 15 Minuten gesperrt, egal von wo die Versuche kommen. Das Protokoll zeigt es an.
- **Backups:** Sie herunterzuladen und einzuspielen braucht jetzt auch das Recht, Rechte zu
  verwalten, denn die Datei enthält alles Geheime des Servers.
- **Volle Server:** Einer allein kann nicht mehr alle Plätze belegen. Das letzte Viertel ist für
  Adressen mit weniger als fünf Verbindungen, Bots und Konten mit Passwort. Dafür dürfen mehr neue
  Leute auf einmal über denselben Router kommen.
- **Dateien über den Server:** Das Relay leitet nur noch zwischen den Clients weiter, nicht mehr ins
  Internet.
- **Reverse-Proxy:** Der Server warnt beim Start, wenn `--trusted-proxy` fehlt.
- **Musik-Bot:** Links spielt das Beispiel nur noch, wenn man es mit `OPENSPEAK_MUSIC_LINKS=1`
  erlaubt.
- **Firewall-Regel:** Der Installer öffnet für alle Benutzer nur noch UDP.

## 0.1.16

- **Icons für Channels:** Channels können jetzt ein eigenes Bild haben, das alle im Channelbaum
  sehen. Wer Channels verwalten darf, klickt in der Weboberfläche unter „Channels“ auf „Icon“ und
  sucht dort nach Symbolen, Spielen und Bildern, ohne Konto. Eigene Bilder gehen auch: als Datei
  oder kopiert, etwa aus Google Bilder, und mit Strg+V eingefügt. Server und Client brauchen dafür
  die neue Version.

## 0.1.15

- **Bildschirm teilen bremst kaum noch:** Mit einer passenden Grafikkarte bleibt dein Bild jetzt
  komplett auf ihr, vom Aufnehmen bis zum Kodieren. Das entlastet den Prozessor, vor allem neben
  einem Spiel, und bringt mehr Bilder pro Sekunde. Geht das bei dir nicht, läuft es wie bisher.
- **Flüssig zuschauen bei 1440p:** Wer einen Bildschirm mit 1440p und 60 FPS ansieht, bekommt jetzt
  fast alle Bilder zu sehen. Bisher kamen viele Rechner nicht hinterher, und das Bild ruckelte alle
  paar Sekunden. Dafür braucht die neue Version, wer zuschaut.

## 0.1.14

- **Flüssiger Bildschirm teilen:** Wer einen Bildschirm mit 1440p oder 4K teilt, verschickt jetzt
  deutlich mehr Bilder pro Sekunde, vor allem neben einem Spiel. Bisher kam der Prozessor mit dem
  Verkleinern auf 1080p nicht hinterher. Nur wer teilt, braucht dafür die neue Version.
- **Bilder pro Sekunde im Verbindungsstatus:** Während du teilst, steht neben der Bitrate, wie viele
  Bilder du gerade wirklich verschickst.

## 0.1.12

- **Bitrate beim Bildschirm teilen:** Beim Teilen wählst du selbst, mit wie viel Mbit/s dein Bild
  gesendet wird. Mehr gibt ein schärferes Bild, weniger lässt mehr von deiner Leitung für Spiele
  und Sprache übrig. Höher als der Server dir erlaubt geht es nicht.
- **Gleiche Schrift in allen Farbschemata:** Schwarz, Nachtblau und Petrol zeigen Text jetzt so
  groß und so scharf wie die normale Darstellung. Die Textgröße stellst du wie bisher in den
  Einstellungen ein.

## 0.1.11

- **Mehrere Admins:** Weitere Administratoren legst du in der Weboberfläche unter „Konten“ an:
  ein neues Konto mit der Gruppe Admin. Jeder hat dann seine eigene Anmeldung.
- **Anmeldung mit Code:** Unter „Mein Konto“ lässt sich eine Authenticator-App wie Aegis,
  Google Authenticator oder Microsoft Authenticator einrichten. Dann braucht die Anmeldung in der
  Weboberfläche nach dem Passwort zusätzlich den Code vom Handy. Wer sein Handy verliert, dem
  schaltet ein anderer Admin die App unter „Konten“ ab, oder auf dem Server
  `openspeak-server account reset-two-factor <Name>`.
- **Verbindungsstatus:** Das Signal-Symbol unten neben den Einstellungen zeigt in Grün, Gelb oder
  Rot, wie gut die Verbindung ist. Ein Klick darauf zeigt Paketverlust in beide Richtungen,
  den Ping zum Server mit Schwankung, Leerlaufzeit, Dateiübertragungen und, wenn sie laufen,
  Bildschirm und Kamera in kbit/s mit dem verwendeten Encoder, jeweils mit dem Verlauf der letzten
  Minute. Den Ping beantworten nur Server ab dieser Version.
- **Eigene Kamera:** Im Kamerafenster siehst du dein Bild jetzt so, wie die anderen es sehen, also
  auch mit „Spiegeln“ richtig herum.
- **Sicherheit (Server):** Wer den Server mit Nachrichten überflutet, wird getrennt. Anmeldungen
  und neue Profile von derselben Adresse sind begrenzt. Eine Sicherung zurückspielen darf nur, wer
  den Server verwalten darf.

## 0.1.10

- **Neues Aussehen:** In den Einstellungen unter „Fenster“ gibt es jetzt Schwarz, Nachtblau und
  Petrol (dunkel oder hell), mit größerer Schrift, abgerundeten Knöpfen und einem luftigeren Chat.
  Voreingestellt bleibt „Nativ“, das bisherige Aussehen.
- **Breites Fenster:** Ziehst du das Fenster breit, steht der Chat neben den Channels statt darunter.
- **Wer spricht**, ist an den Balken aus dem Logo zu erkennen.
- **Webcam drehen und spiegeln:** Ein Rechtsklick auf den Kamera-Knopf dreht dein Bild nach rechts
  oder links oder spiegelt es, auch während die Kamera läuft. Alle sehen es so, wie du es
  einstellst. Dasselbe gibt es in den Einstellungen; OpenSpeak merkt es sich.
- **Für Admins:** Ein Server ohne Passwort ist jetzt erlaubt; dann kommen Gäste immer herein.
- **Sicherheit:** Namen von Dateien und Leuten zeigt OpenSpeak überall als reinen Text. Das
  Serverpasswort geht nur noch an den Server, für den du es eingegeben hast. Bringt ein Link für
  einen bekannten Server einen anderen Schlüssel mit, fragt OpenSpeak jetzt nach, statt ihn
  einfach zu übernehmen. Dateinamen mit versteckten Steuerzeichen, die etwa aus einer EXE
  scheinbar eine PDF machen, werden beim Speichern bereinigt.

## 0.1.9

- **Webcams:** Der Knopf mit der Kamera neben „Bildschirm teilen“ zeigt deine Webcam den anderen im
  Channel. Welche Kamera, stellst du in den Einstellungen ein. Wer die Kamera an hat, hat ein
  Kamera-Symbol neben dem Namen; ein Klick darauf öffnet das Fenster mit den Kameras.
- **Wie in einem Meeting:** Wer zuletzt gesprochen hat, ist groß zu sehen, die anderen klein
  darunter, so viele wie hinpassen. Ein Klick auf eine kleine Kamera hält sie groß, bis du sie
  wieder anklickst oder Esc drückst. Kameras, die nicht hinpassen, werden gar nicht empfangen.
- **Bild im Bild:** Teilt jemand mit Kamera den Bildschirm, liegt die Kamera in einer Ecke seines
  Bildschirms. Per Rechtsklick wählst du die Ecke, „Groß“ oder „Webcams ausblenden“.
- **Für Admins:** Das neue Recht „Webcam zeigen“ hat anfangs dieselben Regeln wie „Bildschirm
  teilen“. Server und Clients brauchen beide 0.1.9 für Webcams.
- **Auflösung und FPS:** Wer zuschaut, sieht in der Leiste unter dem Bild, wie groß die Bilder
  ankommen und wie viele pro Sekunde, zum Beispiel „2560 × 1440 · 60 FPS“.
- **Behoben:** Mit einem zweiten Stream verschwand die Leiste mit Lautstärke und Ton-aus-Knopf.

## 0.1.8

- **Zurück-Knopf:** In der Ansicht mit einem großen Stream gibt es oben links „← Alle anzeigen“.
  Der Knopf erscheint, wenn du die Maus bewegst, und blendet sich nach zwei Sekunden wieder aus.
- **Was du teilst:** Unter dem Chat steht jetzt, welchen Bildschirm oder welches Fenster du
  gerade teilst, zum Beispiel „Du teilst das Fenster „Spiel“. Es schauen zu: Anna“.
- **Grafikkarte oder Prozessor** lässt sich in den Einstellungen während des Teilens umstellen
  und gilt sofort. Ist die Grafikkarte einmal ausgefallen, versucht OpenSpeak es nach dem
  Umstellen wieder, statt erst nach einem Neustart.
- **Ruckler mit der Grafikkarte:** Bilder, die die Grafikkarte verspätet fertig hatte, wurden mit
  dem nächsten Bild zusammen verschickt, und die Zuschauer sahen nur eines davon. Jetzt geht
  jedes Bild für sich und mit seiner eigenen Zeit hinaus.

## 0.1.7

- **Servernamen in der Liste:** Die zuletzt benutzten Server stehen jetzt als „Name (Adresse)“
  in der Liste, auch wenn du dich über die IP verbunden hast. Den Namen übernimmt OpenSpeak vom
  Server und hält ihn aktuell, wenn der Server umbenannt wird. Ein Name, den du einem Favoriten
  selbst gibst, geht weiterhin vor.
- **Mehrere Bildschirme:** Ein Klick auf einen Stream zeigt ihn groß, die anderen stehen klein
  unten in der Mitte. Ein Klick auf eine Vorschau wechselt, Esc oder das Rechtsklick-Menü zeigt
  wieder alle gleich groß. Ein Doppelklick auf den großen Stream schaltet auf Vollbild.

## 0.1.6

- **Immer verschlüsselt:** Alles zwischen OpenSpeak und dem Server ist jetzt verschlüsselt,
  ohne dass du etwas einstellen musst. Der Server stellt sich dafür beim ersten Start selbst
  ein Zertifikat aus.
- **Einmal vertrauen:** Beim ersten Verbinden fragt OpenSpeak, ob du dem Server vertraust, und
  zeigt seinen Schlüssel. Mit einem Link aus dem Webinterface entfällt die Frage. Ändert sich der
  Schlüssel später, warnt OpenSpeak und verbindet nicht.
- Die Einstellungen „Verschlüsselte Verbindung“ und „Zertifikat wählen…“ gibt es nicht mehr.
- **Server:** Das Zertifikat gilt zehn Jahre, erneuert sich selbst und ist im Backup enthalten.
  Ältere Clients werden aufgefordert, auf 0.1.6 zu aktualisieren.

## 0.1.5

- **Einfachere Updates:** Neue Versionen kommen im Hintergrund. Du installierst sie sofort oder
  mit „Beim Beenden installieren“, wenn du OpenSpeak schließt. Wer will, lässt das in den
  Einstellungen immer ohne Nachfrage geschehen.
- **Ohne Adminrechte:** Neue Installationen sind standardmäßig nur für dich, dann fragt Windows
  bei Updates nicht mehr nach. „Für alle Benutzer“ geht weiterhin.
- **Zu alter Client:** Braucht ein Server eine neuere Version, sagt OpenSpeak das und bietet das
  Update gleich an.
- **„Was ist neu?“** zeigt diese Liste direkt in OpenSpeak.
- Der Channelbaum ist weniger eingerückt.

## 0.1.4

- **Beitreten per Link:** Ein Link wie `openspeak://chat.example.org` öffnet OpenSpeak und
  verbindet mit dem Server. Das Webinterface zeigt den passenden Link in der Übersicht.
- **Schutz vor Flooding:** Wer zu viele Nachrichten schreibt oder zu oft den Channel
  wechselt, wird kurz gebremst. Die Grenzen stellen Admins im Webinterface ein.
- **Servername:** Admins können den Server im Webinterface umbenennen; alle sehen den neuen
  Namen sofort.
- Beim Aktualisieren fragt der Installer nicht mehr nach der Desktop-Verknüpfung.

## 0.1.3

- **Bildschirm teilen über die Grafikkarte:** H.264 auf NVIDIA, AMD oder Intel entlastet den
  Prozessor, besonders beim Spielen. Ohne passende Grafikkarte geht es wie bisher mit VP9.
- **Bandbreite pro Gruppe und Profil:** Admins legen fest, wie viel ein geteilter Bildschirm
  nutzen darf.

## 0.1.2

- **Ton beim Bildschirm teilen:** Mit „Ton teilen“ hören Zuschauer das geteilte Programm
  oder den ganzen Rechner, mit eigenem Lautstärkeregler pro Bildschirm.

## 0.1.1

- **Serverliste** mit Favoriten auf der Startseite.
- **Töne** beim Verbinden, Trennen und wenn jemand kommt oder geht.
- **Tasten** für Mikrofon und Ton, die in jedem Programm wirken.
- **Größe und Schriftgröße** einstellbar.
- **Mehrere Bildschirme** gleichzeitig anschauen, nebeneinander oder in eigenen Fenstern.

## 0.1.0

- Erste Version: Sprache, Chat, Bildschirm teilen, Dateien, Profile und das Webinterface.
