# Plan: OpenSpeak für LAN-Partys mit 30–100 Leuten

Stand: 21.12.2026, Version 0.1.18. Grundlage ist das vorläufige Audit von ChatGPT
(„OpenSpeak – Vorläufiges Code-Audit für LAN-Party-Voice“). Jede Aussage darin ist hier gegen den
Code geprüft. Gemessen ist noch nichts: Die Zahlen zu Rechenzeit unten sind Schätzungen, die
Schritt 2 durch Messungen ersetzt.

## 1. Das Audit in Kürze bewertet

Das Audit liest sich gut und stimmt in den Grundzügen: Der Server leitet Opus-Pakete weiter, ohne
sie zu dekodieren. Bei Last und vielen Sprechern ist wirklich noch nichts nachgewiesen. Aber:

- **Die wichtigste Empfehlung ist falsch.** Die Empfangs-Slots auf 32 zu erhöhen löst kein Problem,
  das eine LAN-Party hat. Es würde den Server im schlimmsten Fall um das Vierfache stärker belasten
  (siehe 3.1). Das eigentliche Risiko bei den Slots übersieht das Audit: offene Mikrofone, die Slots
  belegen und so den Orga verstummen lassen.
- **Ein Teil der empfohlenen Tests gibt es schon.** Die Werte für Jitter und Paketverlust in
  Abschnitt 7 des Audits (5 %, 20 %, 40 ms, 400 ms) sind genau die Testfälle in
  [client/tests/network_test.cpp](../client/tests/network_test.cpp). Sie laufen in jedem Build.
- **Die echten Schwachstellen nennt das Audit nicht:** wie teuer die Weiterleitung pro Empfänger ist,
  der Rückfall auf `127.0.0.1` in einem Netz ohne Gateway und die Grenze von 64 Benutzern.

## 2. Befund für Befund

| Audit sagt | Stand im Code | Bewertung |
|---|---|---|
| Frames 20 ms, Opus 32 kbit/s | `frameMs = 20`, `bitrate = 32000` in [audio_engine.hpp:27-30](../client/core/audio_engine.hpp#L27-L30) | stimmt |
| Client hat 8 Empfangs-Slots, Server höchstens 32 | `slots = 8` ([audio_engine.hpp:30](../client/core/audio_engine.hpp#L30)), `MAX_SLOTS = 32` ([engine.rs:26](../server/crates/media/src/engine.rs#L26)) | stimmt. Die Grenze gilt **pro Hörer**, nicht pro Channel oder Server: jeder Client hört höchstens 8 Quellen gleichzeitig (Sprecher, Flüstern, Bots, Ton geteilter Bildschirme) |
| „Prüfen, ob 32 Slots auf Client und Server konsistent sind“ | Der Client handelt die Anzahl per SDP aus, der Server nimmt bis 32 an. Eine Unstimmigkeit kann es nicht geben. | erledigt |
| „Prüfen, ob Slots nach Sprechpausen freigegeben werden“ | Nach 300 ms Stille darf ein anderer Sprecher den Slot nehmen; es wird der am längsten stille gewählt ([slots.rs:155](../server/crates/media/src/slots.rs#L155)). Ist getestet (`idle_slot_is_reused_without_repeating_numbers`). | erledigt |
| „Prüfen, ob wichtige Sprecher bevorzugt werden“ | Werden sie nicht. Wer gerade spricht, behält seinen Slot; der neunte Sprecher ist für diesen Hörer stumm. Gezählt wird das in `voice_packets_no_slot_total` (Prometheus). | stimmt, wichtigster Punkt (Schritt 4) |
| Slots auf 32 erhöhen | Siehe 3.1: mehr Last, kein Nutzen. | **widerlegt** |
| Zentrale Event-Schleife, Lasttest nötig | Eine einzige Tokio-Aufgabe macht alles ([engine.rs:192](../server/crates/media/src/engine.rs#L192)). | stimmt, schärfer als im Audit (3.1) |
| 20 × 50 × 99 = 99 000 Pakete/s | Rechnung stimmt, das Szenario nicht: Mit 8 Slots kommen höchstens 8 Sprecher bei jedem Hörer an, also höchstens 8 × 50 × 99 ≈ 40 000 Kopien/s, und das nur, wenn alle 100 im selben Channel sind. | teilweise |
| Adaptiver Jitter-Buffer, Umsortieren, Verlust | Vorhanden, mit FEC (Opus LBRR) und Tests für genau die genannten Fälle. | **schon getestet** |
| Server muss auf LAN-Adresse lauschen, keine Docker-IP | `compose.yaml` verlangt `OPENSPEAK_ADVERTISE_IP`, sonst startet er nicht. Ohne Docker: siehe 3.2. | Docker erledigt, ohne Docker Lücke |
| ICE-Host-Kandidaten mit LAN-Adresse | Der Server ist ICE-lite und meldet genau einen Kandidaten, die beworbene Adresse. Der Client nutzt keinen externen STUN-Server. | erledigt |
| Anmeldung, Zertifikat ohne externe Dienste | Eigenes Zertifikat, der Client vertraut über den Fingerabdruck. Keine Zertifizierungsstelle, kein OCSP. | erledigt, praktisch testen |
| Wiederverbinden nach kurzem Ausfall | Vorhanden: neuer Versuch nach 1, 2, 5, 10, 30 s ([connection.cpp:1082](../client/app/connection.cpp#L1082)). | vorhanden, praktisch testen |
| Ports 9870 TCP, 9871 UDP | Stimmt. Dazu 9872 UDP (Dateien) und 9880–9979 UDP (Relay für Dateien). | unvollständig |
| Benutzerlimit 100 | Standard ist **64** (`OPENSPEAK_MAX_USERS`). | übersehen |
| Bildschirm und Dateien aus | Geht schon: `OPENSPEAK_MAX_SCREEN_KBPS=0`, `OPENSPEAK_NO_FILES`. | erledigt |
| Unautorisierte UDP-Pakete, übergroße Pakete, Fluten | DTLS-SRTP immer; fremde Datagramme werden verworfen; Opus höchstens 1275 Byte; höchstens 120 Pakete/s pro Sender. Rechte (Mute, Taub, Flüstern) prüft der Server, mit Tests in [voice.rs](../server/crates/server/tests/voice.rs). | weitgehend erledigt, Rest in 3.3 |
| Kein Cargo, nichts gebaut | Bei uns läuft alles in CI und auf der VM. | trifft hier nicht zu |

## 3. Was das Audit übersieht

### 3.1 Die Weiterleitung kostet pro Empfänger viel

Für jede Kopie eines Pakets macht der Server in
[`send_audio`](../server/crates/media/src/engine.rs#L529): Nummern umschreiben, SRTP verschlüsseln,
str0m die Zeit weiterdrehen (`handle_input(Timeout)`), alles Ausstehende des Empfängers abfragen
(`drive_listener`) und ein `send_to` als eigenen Systemaufruf. Das alles in einer einzigen Aufgabe,
also auf einem Kern. Geschätzt sind das 10–20 µs je Kopie.

| Szenario | Kopien/s | geschätzte Last (ein Kern) |
|---|---|---|
| 100 in einem Channel, 1 Sprecher (Ansage) | 5 000 | 5–10 % |
| 100 verteilt auf 10 Channels, 15 Sprecher | ca. 7 000 | 7–14 % |
| **Erwarteter Fall:** 100 verteilt, davon 20 in einem Channel mit 8 Sprechern, dazu 15 Sprecher in den übrigen | ca. 15 000 | 15–30 % |
| 100 in einem Channel, 8 Sprecher (8 Slots) | 40 000 | 40–80 % |
| dasselbe mit 32 Slots und 30 Sprechern | 150 000 | **150–300 %, überlastet** |

Daraus folgt: Die 8 Slots schützen den Server gerade. Und schon bei 8 Sprechern in einem großen
Channel kann es knapp werden. Ein Kern, der nicht hinterherkommt, verzögert alle, nicht nur den
großen Channel.

Auf den LAN-Partys verteilen sich die Leute auf mehrere Channels; ab und zu sitzen 10–20 in einem
(Antwort vom 21.12.2026). „100 in einem Channel“ ist damit ein Grenzfall, kein Alltag. Für den
erwarteten Fall reicht ein Kern nach der Schätzung gut. Schritt 3 wird damit wahrscheinlich klein;
ob er nötig ist, entscheidet die Messung.

Zwei kleinere Kosten kommen hinzu: Jedes eingehende Datagramm sucht seinen Absender, indem es alle
Verbindungen fragt ([engine.rs:346](../server/crates/media/src/engine.rs#L346)), und die
UDP-Puffer des Sockets haben die Standardgröße des Systems. Bei einem kurzen Stau verwirft der Kernel
dann Pakete, ohne dass es eine Zahl dafür gibt.

### 3.2 Ohne Gateway meldet der Server `127.0.0.1`

[`detect_ip`](../server/crates/server/src/lib.rs#L168) fragt die Routing-Tabelle nach dem Weg ins
Internet. Hat das LAN keinen Standard-Gateway (ein Switch ohne Router, wie auf manchen LAN-Partys),
schlägt das fehl, und der Server bewirbt `127.0.0.1`. Die Anmeldung klappt dann, aber niemand hört
etwas. Betrifft nur den Start ohne Docker und ohne `--advertise-ip`, zum Beispiel unter Windows.

### 3.3 Kleinere Punkte

- **Benutzerlimit:** Standard 64. Für 100 Leute muss `OPENSPEAK_MAX_USERS` gesetzt werden; eine
  Anleitung für LAN-Partys fehlt.
- **Datagramme von Fremden:** Jedes kostet die Suche über alle Verbindungen (3.1). Eine Flut aus dem
  LAN bremst so alle. Behebt sich mit Schritt 3b.
- **Anmeldungen hinter einem Router:** Der Server nimmt von einer Adresse 30 Anmeldungen auf einmal
  an, danach eine alle 2 s. Im LAN hat jeder seine eigene Adresse, das stört nicht. Steht der Server
  aber im Internet und die ganze Party sitzt hinter einem Router, dauert es nach einem
  Server-Neustart bei 100 Leuten etwa 2,5 Minuten, bis alle wieder drin sind (beim Lasttest gefunden).
- **Offene Mikrofone:** Wer mit Sprachaktivierung und zu niedriger Schwelle tippt, belegt einen Slot,
  solange keine 300 ms Stille sind. Bei 8 solchen ist ein Channel für alle anderen stumm.

## 4. Schritte

### Schritt 1 – Schnelle Korrekturen für das LAN (klein, ohne Messung)

1. `detect_ip`: Schlägt der Weg ins Internet fehl, die erste private IPv4-Adresse einer Schnittstelle
   nehmen. Findet sich keine, laut warnen statt still `127.0.0.1` zu bewerben.
2. UDP-Puffer des Medien-Sockets vergrößern (zum Beispiel 4 MiB, über `socket2`) und die Größe, die
   das System tatsächlich gibt, beim Start loggen.
3. Anleitung `docs/lan-party.md`: Ports (alle vier), `OPENSPEAK_MAX_USERS=100`, Bildschirm und Dateien
   aus, feste IP, Betrieb ohne Internet, Grafana für die Last.

Fertig, wenn: Test für die Adresswahl ohne Gateway grün; Anleitung vorhanden.

### Schritt 2 – Lastgenerator (Kern des Plans)

Ein Werkzeug `openspeak-loadgen` (Rust, neues Crate unter `server/crates/`), das viele künstliche
Clients startet: echte Anmeldung über WebSocket, echtes WebRTC mit str0m auf der Client-Seite, kein
Audio-Gerät. Sprecher schicken 50 Pakete/s mit einer festen Opus-Nutzlast, in der die Sendezeit
steht. Da alle künstlichen Clients im selben Prozess laufen, misst jeder Hörer die Verzögerung über
den Server direkt.

Es gibt aus: Verzögerung (Median, p95, p99, Maximum), Verluste, Pakete ohne Slot. Dazu liest es vom
Server `/metrics`: die Weiterleitungszeit gibt es dort schon als Histogramm, CPU und RAM über Grafana.

Szenarien:

| Verbunden | Channels | Gleichzeitige Sprecher |
|---|---|---|
| 30 / 60 / 100 | 1 | 1, 4, 8, 16 |
| 100 | 10 (gleich groß) | 15, 30 |
| 100 | 1 groß + 9 kleine | 8 im großen, je 2 in den kleinen |
| **100** | **1 mit 20 Leuten + 8 mit je 10** | **8 im großen, je 2 in den kleinen (Hauptszenario)** |
| 20 | 1 | 8, 12, 16 (wie oft wird jemand wegen fehlender Slots nicht gehört?) |

Laufen lassen auf der VM (Windows) und auf dem Debian-Testserver (Docker), der Generator auf einem
anderen Rechner, damit er nicht mit dem Server um die CPU kämpft.

Ziel für „bestanden“ (Vorschlag): im Hauptszenario Weiterleitung p99 unter 5 ms, kein Verlust außer
durch fehlende Slots, Server unter 25 % eines Kerns. Der Grenzfall „100 in einem Channel, 8
Sprecher“ darf langsamer sein, soll aber nicht hängen oder Pakete verlieren.

Fertig, wenn: Tabelle mit gemessenen Werten in diesem Dokument unter „Ergebnisse“.

### Schritt 3 – Weiterleitung schneller machen (nur so weit, wie Schritt 2 es verlangt)

Der Reihe nach, nach jedem Teil neu messen:

- a) Empfänger nicht nach jeder Kopie abfragen, sondern die betroffenen merken und einmal pro
  Durchgang der Schleife senden lassen. Spart vermutlich den größten Teil.
- b) Absender eines Datagramms über eine Tabelle Adresse → Verbindung finden; nur für unbekannte
  Adressen (neue ICE-Anfragen) alle fragen. Behebt auch die Flut aus 3.3.
- c) Mehrere Pakete mit einem Systemaufruf senden (`sendmmsg` unter Linux).
- d) Erst wenn das alles nicht reicht: die Verbindungen auf mehrere Threads verteilen. Das ist ein
  großer Umbau und nur nötig, wenn ein Kern für 100 Leute nicht reicht. *(Erledigt am 21.12.2026,
  siehe „Ergebnisse“.)*

Fertig, wenn: die Ziele aus Schritt 2 erreicht sind.

### Schritt 4 – Slots: Vorrang statt mehr Slots

Die Anzahl bleibt bei 8. Stattdessen:

1. **Vorrang-Sprecher:** neues Recht (z. B. „Mit Vorrang sprechen“), standardmäßig für Admins. Wer es
   hat, bekommt immer einen Slot: Ist keiner frei, nimmt der Server den, dessen Sprecher am längsten
   ohne Pause redet. Getestet wie die übrigen Fälle in `slots.rs`.
2. **Sichtbar machen, wer nicht gehört wird:** Der Server weiß, wem er mangels Slot nichts schickt.
   Er meldet das dem Client, der den Sprecher dann z. B. mit einem durchgestrichenen Lautsprecher
   zeigt. Sonst merkt niemand, dass jemand ungehört redet.
3. Erst wenn Schritt 2 zeigt, dass Luft ist, und jemand es wirklich braucht: Slots im Client
   einstellbar machen (8 oder 16). Nicht 32.

Fertig, wenn: Vorrang und Anzeige in einer Version, mit Tests.

### Schritt 5 – Ende-zu-Ende mit echten PCs (braucht dich)

Die Kette ohne Server ist schon im Test simuliert. Was fehlt, ist die echte Kette Mikrofon → Server →
Lautsprecher. Vorschlag: Ein PC spielt Klicks ab, die per Kabel in sein Mikrofon gehen; ein zweiter PC
nimmt seine Ausgabe auf, ebenfalls per Kabel zurück auf denselben Recorder. Der Abstand der Klicks
ist die Verzögerung. Alternativ ein Prüfmodus im CLI-Client (`--latency-probe`), der Klicks sendet
und im Empfang sucht. Das misst dann alles außer den Soundkarten.

Erwartung laut Simulation: um 70 ms plus Gerätelatenz.

### Schritt 6 – Langzeittest

8 Stunden auf dem Debian-Testserver: Lastgenerator mit 100 Clients, die nach Zufall sprechen, den
Channel wechseln, die Verbindung trennen und wiederkommen; dazu 2–3 echte Clients. Grafana
beobachtet RAM, CPU und Weiterleitungszeit. Der Generator bekommt dafür einen Modus „Dauerlauf“.

Fertig, wenn: RAM nach 8 Stunden nicht stetig gestiegen, keine Abstürze, Werte wie in Schritt 2.

### Schritt 7 – Ohne Internet (braucht dich)

Checkliste für einen echten Test im LAN, Router-Uplink gezogen:

- [ ] Server startet, bewirbt die richtige Adresse (Log-Zeile „voice on udp://…“)
- [ ] Bestehende Clients sprechen weiter
- [ ] Neue Clients verbinden sich, auch zum ersten Mal (Fingerabdruck bestätigen)
- [ ] Server-Neustart, Clients kommen von selbst wieder
- [ ] Update-Prüfung des Clients scheitert leise, ohne Hänger
- [ ] Dasselbe in einem Netz ganz ohne Gateway (prüft Schritt 1.1)

## 5. Reihenfolge und Aufwand

| Schritt | Aufwand | Braucht dich |
|---|---|---|
| 1 Schnelle Korrekturen | klein | nein |
| 2 Lastgenerator | mittel bis groß | nur zum Freigeben des Testservers |
| 3 Weiterleitung | je nach Messung klein bis groß | nein |
| 4 Vorrang und Anzeige | mittel | Entscheidung zum Recht |
| 5 Echte Latenz | klein | ja, zwei PCs |
| 6 Langzeittest | klein (nach 2) | nein |
| 7 Ohne Internet | – | ja |

Schritt 1 und 2 können sofort beginnen. 3 und 4 hängen von den Messungen aus 2 ab.

## 6. Offene Fragen

- ~~Wie sieht die LAN-Party aus?~~ Beantwortet am 21.12.2026: verteilt auf mehrere Channels, ab und
  zu 10–20 Leute in einem. Schritt 3 hat damit niedrige Priorität; Schritt 4 bleibt wichtig, weil in
  einem Channel mit 20 Leuten leicht mehr als 8 gleichzeitig reden oder offene Mikrofone haben.
- Soll der Vorrang ein eigenes Recht sein, oder reicht „Admins haben immer Vorrang“?
- Darf der Lastgenerator auf dem Debian-Testserver laufen (er erzeugt dort viel Verkehr)?

## Ergebnisse

**21.12.2026, Lasttest auf dem Debian-Testserver**, Einzelheiten in
[loadgen-plan.md](loadgen-plan.md#ergebnisse):

- Hauptszenario mit 100 Leuten (eine Gruppe mit 20, acht mit 10): nichts verloren, Verzögerung durch
  den Server im Median 1,2 ms, p99 5 ms. CPU im Mittel 36 % eines Kerns.
- Alle in einem Channel, 8 reden: Mit 30 Leuten gut (53 % CPU), mit 60 am Limit (p99 73 ms), mit 100
  überlastet: 37 % Verlust, 32 Clients fliegen raus.
- Eine Kopie kostet 40–50 µs statt der geschätzten 10–20 µs. **Schritt 3 rückt damit vor Schritt 4.**
  Schritt 1.2 (größere UDP-Puffer) hilft gegen das Verwerfen bei kurzen Spitzen, aber nicht gegen
  Dauerüberlast.

**21.12.2026, nach Schritt 3a–c:** Eine Kopie kostet 28 statt 50 µs. Das Hauptszenario braucht 30 %
statt 36 % eines Kerns. 60 Leute in einem Channel mit 8 Sprechern gehen jetzt ohne Verlust (vorher
p99 73 ms), 100 in einem Channel mit 8 Sprechern bleiben zu viel für einen Kern (12,5 % Verlust statt
37 %). Was jetzt noch hilft, ist Schritt 3d: mehrere Kerne.

**21.12.2026, nach Schritt 3d:** Die Sitzungen sind auf einen Teil je Kern verteilt (höchstens 8).
100 Leute in einem Channel mit 8 Sprechern gehen jetzt ohne Verlust, p99 9,4 ms bei 1,4 von 4
Kernen. Im Hauptszenario halbiert sich die Verzögerung (p99 2,3 statt 4,2 ms); die CPU-Summe steigt
dafür von 30 auf 45 % eines Kerns. **Schritt 3 ist damit abgeschlossen.** Als Nächstes Schritt 4
(Vorrang) und, wenn gewünscht, eine Messung mit mehr Slots je Hörer (`--slots 12` und `16`).

**21.12.2026, mehr Slots gemessen** (Einzelheiten in [loadgen-plan.md](loadgen-plan.md#ergebnisse)):
Mehr Slots kosten nur, wenn wirklich mehr als 8 gleichzeitig reden. 12 Slots gehen auch im
schlimmsten Fall (100 in einem Channel, 12 reden dauernd) ohne Verlust bei 2 von 4 Kernen; 16 Slots
im schlimmsten Fall (16 reden) brauchen 2,6 Kerne und zeigen erste Spuren von Überlast. Damit ist
Schritt 4.3 kein Risiko mehr: Der Client kann 8, 12 oder 16 Slots anbieten, der Server braucht
dafür nichts Neues. Vorschlag: Standard 12, Auswahl 8/12/16 in den Einstellungen.

**21.12.2026, eingebaut:** Einstellungen → Stimme → „Andere hören“: 8, 12 oder 16 gleichzeitig hörbare
Sprecher, Standard 12, wirkt beim nächsten Verbinden. Damit der Ton geteilter Bildschirme keinen
dieser Plätze mehr belegt, gibt es den Plan [screen-sound-plan.md](screen-sound-plan.md).

**21.12.2026, Bildschirm-Ton auf eigenen Plätzen gebaut:** 4 eigene Empfangs-Plätze für den Ton
geteilter Bildschirme. Auf dem Testserver mit 100 Clients, 12 Sprechern und 2 bzw. 4 Bildschirmen mit
Ton fehlt keine Stimme und kein Bildschirm-Ton mehr (vorher bis zu 29 % der Stimmen). Einzelheiten in
[screen-sound-plan.md](screen-sound-plan.md#7-ergebnisse).
