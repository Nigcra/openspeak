# Plan: Lastgenerator mit 100 Clients für den Debian-Testserver

Stand: 21.12.2026, Version 0.1.18 (der Testserver läuft noch mit 0.1.17). Gehört zu Schritt 2 und 6
in [lan-voice-plan.md](lan-voice-plan.md). Schritt 1–3 sind gebaut
([server/crates/loadgen](../server/crates/loadgen)) und gegen einen lokalen Server erprobt; auf dem
Testserver liefen am 21.12.2026 A bis F mit 30, 60 und 100 Clients (siehe „Ergebnisse“).

## Ziel

100 künstliche Clients melden sich am Testserver `10.10.80.224` an, verteilen sich auf Gruppen wie
auf einer LAN-Party, reden, wechseln die Gruppe, gehen und kommen wieder. Gemessen wird:

1. **Läuft es?** Hört jeder genau die, die er hören soll, und niemanden sonst?
2. **Wie schnell?** Verzögerung durch den Server (Median, p95, p99, Maximum).
3. **Was geht verloren?** Pakete, und warum: Netz, fehlender Slot oder Server zu langsam.
4. **Was kostet es?** CPU und RAM des Servers.

## 1. Was es schon gibt

- **Ein vollständiger Client in Rust** steckt in den Server-Tests
  ([tests/common/mod.rs](../server/crates/server/tests/common/mod.rs)): Anmeldung mit Profil,
  WebSocket, ICE, DTLS, SRTP über str0m, `join`, `speak`, Empfang. Der Lastgenerator baut darauf auf.
- **Messwerte im Server:** `/metrics` zählt Pakete rein und raus, verworfene, solche ohne Slot, und
  misst die Zeit für die Weiterleitung als Histogramm.
- **Temporäre Channels:** Normale Benutzer dürfen sie anlegen (`create_temporary_channels`), sie
  verschwinden, wenn sie leer sind. Der Lastgenerator legt seine Gruppen so an und hinterlässt nichts.

## 2. Aufbau

Neues Crate `server/crates/loadgen`, Programm `openspeak-loadgen`. Ein Prozess mit einer Tokio-Laufzeit;
jeder künstliche Client ist eine eigene Aufgabe mit eigener WebSocket-Verbindung, eigenem UDP-Socket
und eigener str0m-Verbindung. Nichts davon kürzt ab: Der Server sieht 100 Clients, die sich genau wie
echte verhalten.

```
openspeak-loadgen --server 10.10.80.224:9870 --key KEJZF7qI… \
                  --clients 100 --scenario lan-party --duration 10m \
                  --metrics-token … --out ergebnisse.json
```

**Die Client-Teile** aus den Tests werden in ein Modul des neuen Crates übernommen. Die Tests selbst
bleiben unverändert, damit dieser Plan sie nicht gefährdet. Neu dazu kommt:

- **TLS mit festem Fingerabdruck:** Der Testserver hat ein eigenes Zertifikat. Der Lastgenerator
  prüft den Schlüssel gegen `--key`, wie der echte Client.
- **8 Empfangs-Slots**, wie der echte Client sie aushandelt.
- **Feste Namen `lg-001` … `lg-100`** mit Profilen aus dem Namen. Bei jedem Lauf sind es dieselben
  Profile, die Datenbank wächst also nicht mit jedem Lauf.

**Messung in jedem Paket.** Ein Sprecher schickt alle 20 ms ein Paket. Darin steckt ein gültiges
Opus-Paket mit Stille. Im Füllbereich, den Opus erlaubt und den Decoder überspringen, stehen:
Kennung des Laufs, Nummer des Sprechers, laufende Nummer, Sendezeit. Ein echter Client, der in so
einen Channel gerät, hört also Stille und kein Rauschen. Da Sender und Hörer im selben Prozess
laufen, gilt für beide dieselbe Uhr; es braucht keinen Uhrenabgleich.

**Was jeder Hörer prüft:**

| Prüfung | Fehler, den sie findet |
|---|---|
| Absender (erstes CSRC) gleich Sprecher im Paket | Slot falsch umgeschrieben |
| Sprecher ist in meiner Gruppe | Sprache läuft in andere Gruppen über |
| Nach meinem Wechsel nichts mehr aus der alten Gruppe (nach 200 ms Schonfrist) | Route zu spät umgestellt |
| Lücken in den Nummern eines Sprechers | Verlust |
| Sprecher redet, kommt aber nie an, und `no_slot` steigt | Slots voll (erwartet bei mehr als 8) |
| Doppelte Pakete | Fehler im Umschreiben |

**Was der Generator selbst misst:** wie pünktlich er sendet. Läuft er unter Windows, sind Timer
ungenau; da die Sendezeit erst beim tatsächlichen Senden gestempelt wird, verfälscht das die
Verzögerung nicht. Die Abweichung steht trotzdem im Bericht.

**Vom Server liest er** vor und nach jedem Abschnitt:

- `/metrics` (Pakete, `no_slot`, verworfen, Histogramm der Weiterleitung). Braucht
  `OPENSPEAK_METRICS_TOKEN`, weil Anfragen durch Docker nicht als „vom selben Rechner“ gelten.
- Über SSH alle 5 s: CPU und RAM des Containers (`docker stats`) und die UDP-Fehler des Kernels
  (`RcvbufErrors`, `SndbufErrors` aus `/proc/net/snmp` im Netz des Containers). Letztere zeigen, ob
  Pakete schon vor dem Server verloren gehen.

## 3. Szenarien

Jedes Szenario läuft 5–10 Minuten, alle hintereinander in einem Lauf (`--scenario all`). Redende
Clients sprechen wie Menschen: 1–6 s am Stück, dann 2–10 s Pause, zufällig, aber mit festem Startwert,
damit sich Läufe vergleichen lassen.

| # | Name | Aufbau | Was es zeigen soll |
|---|---|---|---|
| A | Leerlauf | 100 in der Lobby, niemand redet | Grundlast, Anmeldung von 100 auf einmal |
| B | **LAN-Party** (Hauptszenario) | 1 Gruppe mit 20, 8 Gruppen mit 10; im großen reden bis zu 8, in den kleinen je bis zu 3 | Normalbetrieb |
| C | Gruppenwechsel | wie B, dazu wechselt alle 5 s jemand die Gruppe; ab und zu ziehen 10 auf einmal um („nächste Runde“) | Routen, Slots nach Wechsel, kein Überlaufen von Sprache |
| D | Volle Slots | 20 in einer Gruppe, 12 reden gleichzeitig, 2 davon ohne Pause (offenes Mikrofon) | Wie viele bleiben ungehört; werden Slots nach Pausen frei |
| E | Ansage | alle 100 in einer Gruppe, 1 Sprecher, danach 8; mit `--slots` über 8 zuletzt so viele Sprecher wie Slots (E3) | Grenzfall für die Weiterleitung |
| F | Kommen und Gehen | wie B, jede Minute trennen sich 10 % und melden sich nach 1–30 s neu an | Aufräumen, Wiederverbinden, Speicher |
| G | Server-Neustart | wie B, dann `docker compose restart` über SSH | Kommen alle von selbst wieder, wie lange dauert es |
| H | Dauerlauf | B + C + F gemischt, 8 Stunden (`--duration 8h`) | Speicher, Stabilität |
| I | Bildschirm-Ton | I1: 20 in einer Gruppe, 2 teilen ihren Bildschirm mit Ton, alle sehen beide an, 12 reden; I2: alle in einer Gruppe, 4 Bildschirme mit Ton, 12 reden | Eigene Plätze für Bildschirm-Ton: fehlt keine Stimme und kein Ton; mit `--screen-sound-among-voices` wie ältere Clients |

G startet den Testserver neu und läuft nur mit `--allow-restart`.

Seit dem 21.12.2026 handeln die Clients wie der echte Client standardmäßig 12 Slots aus (`--slots`,
vorher 8). I läuft nur, wenn es genannt wird (`--scenario i`). Die simulierten Clients teilen dabei
keinen Bildschirm im eigentlichen Sinn: Sie melden das Teilen an und schicken nur den Ton.

Der Server erlaubt jedem Client höchstens 5 Channel-Wechsel in 30 s; das Anlegen eines temporären
Channels zählt mit. Die Szenarien bleiben weit darunter (jeder einzelne Client wechselt in C etwa
einmal pro Minute). Eine Ablehnung `too_many_channel_changes` zählt als Fehler des Generators, nicht
des Servers.

## 4. Bericht

Am Ende eine Tabelle auf der Konsole und eine JSON-Datei, je Szenario:

- Verzögerung durch den Server: Median, p95, p99, Maximum
- Verlust in %, aufgeteilt in: Netz/Server, kein Slot
- Fehler aus den Prüfungen oben (soll 0 sein, außer „kein Slot“ in D)
- Server: CPU (Mittel und Spitze), RAM am Anfang und Ende, Weiterleitungszeit p99 aus `/metrics`
- Kernel: UDP-Fehler
- Generator: Pünktlichkeit des Sendens

Die Ergebnisse kommen in [lan-voice-plan.md](lan-voice-plan.md) unter „Ergebnisse“.

**Bestanden** (Vorschlag), für B und C: p99 unter 5 ms, Verlust unter 0,1 %, keine Fehler, Server
unter 25 % eines Kerns, keine UDP-Fehler im Kernel. E darf langsamer sein, aber nichts verlieren.
H: RAM am Ende höchstens 10 % über dem nach der ersten Stunde.

## 5. Was am Testserver nötig ist

Der Testserver (4 Kerne, 3,8 GB RAM) läuft mit 0.1.17 und Standardwerten. Vor dem ersten Lauf, mit
deinem OK:

1. Auf **0.1.18** aktualisieren (vorher Sicherung von db, wal und shm, wie bisher).
2. In `.env`: `OPENSPEAK_MAX_USERS=140` und ein `OPENSPEAK_METRICS_TOKEN`. Warum 140: Standard ist
   64, und eine einzelne Adresse bekommt nur drei Viertel der Plätze
   ([flooding.rs](../server/crates/server/tests/flooding.rs), `one_address_does_not_take_the_last_places`).
   Alle 100 künstlichen Clients kommen von der VM, also braucht es mindestens 134 Plätze.
3. UDP-Puffer des Systems sind klein (`rmem_max` 212992 Byte). Für die ersten Läufe **so lassen**:
   Wir wollen sehen, ob es damit schon Verluste gibt. Erst wenn ja, vergrößern (Schritt 1.2 im
   LAN-Plan) und neu messen.

Der Generator läuft auf der VM, nicht auf dem Testserver, damit er nicht mit dem Server um die CPU
kämpft. Verkehr im Hauptszenario: etwa 15 000 Pakete/s vom Server zur VM, rund 20 Mbit/s.

Wer während eines Laufs mit einem echten Client auf dem Testserver ist, sieht 100 `lg-…`-Benutzer
und hört in deren Gruppen Stille. Läufe deshalb vorher ankündigen, falls jemand anderes den
Testserver nutzt.

## 6. Schritte

1. **Crate und Client:** Client-Teile aus den Tests übernehmen, TLS mit Fingerabdruck, Paket mit
   Messdaten. Prüfung: 2 künstliche Clients gegen einen lokalen Server hören einander, Verzögerung
   wird gemessen.
2. **Szenario-Steuerung und Prüfungen:** Gruppen anlegen, wechseln, reden nach Muster, alle
   Prüfungen aus Abschnitt 2. Prüfung: Lauf mit 20 Clients gegen einen lokalen Server ohne Fehler;
   ein absichtlich eingebauter Fehler (Hörer in falscher Gruppe) wird gemeldet.
3. **Messwerte vom Server und Bericht:** `/metrics`, SSH-Abfragen, JSON und Tabelle.
4. **Erster Lauf auf dem Testserver** (nach deinem OK für Abschnitt 5): A bis F mit 30, dann 60, dann
   100 Clients. Ergebnisse eintragen.
5. **Je nach Ergebnis:** Korrekturen aus Schritt 3 und 4 des LAN-Plans, dann neu messen.
6. **G und H:** Neustart-Test und 8-Stunden-Lauf.

Schritt 1–3 brauchen den Testserver nicht.

## 7. Grenzen

- Es wird kein echtes Audio aufgenommen oder abgespielt. Mikrofon, Soundkarte, Echo-Unterdrückung und
  der Jitter-Buffer des echten Clients sind nicht Teil der Messung; dafür gibt es Schritt 5 im
  LAN-Plan und [network_test.cpp](../client/tests/network_test.cpp).
- Alle 100 Clients kommen von einer Adresse. Das ist auch auf einer echten LAN-Party nicht so (jeder
  hat seine eigene), zeigt aber die Grenze je Adresse (siehe Abschnitt 5).
- Die VM und der Testserver hängen am selben Netz; ein echtes LAN mit vielen Switches und WLAN ist
  das nicht.

## Benutzung

```
cd server
cargo build --release -p openspeak-loadgen

# Ausprobieren, mit einem Server im selben Prozess:
target/release/openspeak-loadgen --local --clients 20 --seconds 15s

# Gegen den Testserver (nach Abschnitt 5):
target/release/openspeak-loadgen --server 10.10.80.224:9870 --key <Fingerabdruck> \
    --clients 100 --seconds 5m --metrics-token <Token> \
    --ssh "-i ~/.ssh/openspeak_debian root@10.10.80.224" --out lauf.json
```

`--scenario` wählt aus (`a,b,c` …, `all` = A bis F); G braucht zusätzlich `--allow-restart`, H läuft
`--duration` lang (Standard 8h). `--slots` ändert die Empfangs-Slots, `--seed` den Zufall.

Abweichend vom Plan: D ist zweigeteilt. **D1** hat 2 offene Mikrofone und 10 normale Sprecher, **D2**
12 Dauersprecher. Bei D2 fehlt jedem Hörer genau ein Drittel, das macht die Slot-Grenze direkt
sichtbar.

Zwei Tests in `cargo test` lassen 8 bzw. 4 Clients gegen einen Server im selben Prozess laufen. Ein
absichtlich eingebauter Fehler im Server (Sprache an alle Channels) wurde von ihnen gemeldet.

## Ergebnisse

### 21.12.2026, Debian-Testserver (0.1.19, 4 Kerne), Generator auf der VM

Je Szenario 2 Minuten (30 und 60 Clients) bzw. 5 Minuten (100 Clients). CPU ist die des Containers in
Prozent eines Kerns, Mittel und Spitze.

| Szenario | Clients | Verzögerung Median / p99 | fehlt | CPU | Auffällig |
|---|---|---|---|---|---|
| B LAN-Party | 30 | 0,6 / 1,3 ms | 0 % | 12 / 19 % | – |
| B LAN-Party | 60 | 1,0 / 3,5 ms | 0 % | 21 / 33 % | – |
| **B LAN-Party (20 + 8 × 10)** | **100** | **1,2 / 5,0 ms** | **0 %** | **36 / 51 %** | – |
| C Gruppenwechsel | 100 | 1,2 / 5,4 ms | 0 % | 38 / 55 % | – |
| D1 2 offene Mikrofone + 10 Sprecher (20er-Gruppe) | 100 | 1,3 / 4,6 ms | 1,1 % (kein Slot) | 25 / 38 % | – |
| D2 12 gleichzeitig (20er-Gruppe) | 100 | 1,7 / 5,9 ms | 29,8 % (kein Slot, erwartet) | 39 / 42 % | – |
| E1 alle in einem Channel, 1 Sprecher | 100 | 2,6 / 5,7 ms | 0 % | 26 / 29 % | – |
| E2 alle in einem Channel, 8 Sprecher | 30 | 1,8 / 4,4 ms | 0 % | 53 / 56 % | – |
| E2 alle in einem Channel, 8 Sprecher | 60 | 14,5 / 72,7 ms | 0,1 % | 125 / 131 % | 142 Pakete vom Kernel verworfen |
| **E2 alle in einem Channel, 8 Sprecher** | **100** | **91,5 / 140 ms** | **37 %** | **131 / 136 %** | **259 268 vom Kernel verworfen, 32 Clients rausgeflogen** |
| F Kommen und Gehen | 100 | 1,3 / 5,4 ms | 0 % | 37 / 59 % | – |

In keinem Szenario hörte jemand eine falsche Gruppe, einen falschen Absender oder doppelte Pakete.
RAM: 47 MiB mit 100 Clients im Leerlauf, 64 MiB am Ende.

**Was daraus folgt:**

- **Der Normalfall hält mit 100 Leuten.** Das Hauptszenario B verliert nichts, die Verzögerung durch
  den Server bleibt um 1 ms (p99 5 ms). Mit 36 % im Mittel liegt die CPU aber über dem Ziel von 25 %.
- **Ein großer Channel mit vielen Sprechern überlastet den Server.** Die Weiterleitung läuft auf einem
  Kern. Ab etwa 20 000 Kopien pro Sekunde (60 Leute in einem Channel, 8 reden) ist er voll. Dann
  verwirft der Kernel Pakete, darunter die für die Verbindungsprüfung, und Clients fliegen raus. Das
  trifft alle auf dem Server, nicht nur den großen Channel.
- **Eine Kopie kostet etwa 40–50 µs**, mehr als die 10–20 µs aus der Schätzung im LAN-Plan.
  Schritt 3 dort (Weiterleitung schneller machen) ist damit wichtiger als gedacht.
- **Die Slot-Grenze arbeitet genau wie berechnet:** In D2 fehlt jedem Hörer ein Drittel, und zwar
  genau die Pakete, die der Server als „ohne Slot“ zählt.

**Anmeldegrenze je Adresse:** Der Server lässt von einer Adresse 30 Anmeldungen auf einmal zu, danach
eine alle 2 s (`LOGIN_RATE`). Der erste Versuch mit 60 und 100 Clients scheiterte daran; seitdem
meldet der Generator ab dem 29. Client nur alle 2,1 s einen an (100 Clients in 155 s).

**Grenzen dieser Messung:** Der Generator läuft unter Windows. Sein 20-ms-Takt kommt dort bis zu
16 ms zu spät (p99), er sendet also stoßweise. Die gemessene Verzögerung verfälscht das nicht, weil
jedes Paket erst beim Senden gestempelt wird. Für den Server ist die Last aber etwas ungleichmäßiger
als mit echten Clients. In A mit 60 Clients kamen 4440 „fremde“ Pakete an: Ein echter Mensch auf
dem Server sprach gut eine Sekunde in der Lobby.

### 21.12.2026, nach Schritt 3a–c (gebündelt senden), Debian-Testserver

Probeweise eingesetzter Build mit Schritt 3a–c aus dem LAN-Plan: Empfänger werden einmal pro Durchgang
abgearbeitet, bis zu 64 Datagramme pro Durchgang gelesen, alles Ausgehende unter Linux mit
`sendmmsg` gesendet, Absender über eine Tabelle gefunden. Je Szenario 2 Minuten. Danach lief wieder
0.1.19.

| Szenario | Clients | vorher Median / p99 | nachher Median / p99 | vorher CPU | nachher CPU | fehlt nachher |
|---|---|---|---|---|---|---|
| B LAN-Party | 100 | 1,2 / 5,0 ms | 1,3 / 4,2 ms | 36 % | 30 % | 0 % |
| C Gruppenwechsel | 100 | 1,2 / 5,4 ms | 1,2 / 4,1 ms | 38 % | 30 % | 0 % |
| D2 12 gleichzeitig | 100 | 1,7 / 5,9 ms | 1,8 / 4,8 ms | 39 % | 30 % | 29,8 % (Slots) |
| E1 Ansage | 100 | 2,6 / 5,7 ms | 2,8 / 5,3 ms | 26 % | 22 % | 0 % |
| **E2 alle in einem, 8 Sprecher** | **60** | 14,5 / 72,7 ms | **3,7 / 12,4 ms** | 125 % | **67 %** | **0 %** |
| E2 alle in einem, 8 Sprecher | 100 | 91,5 / 140 ms, 37 % fehlen | 73 / 114 ms, 12,5 % fehlen | 131 % | 141 % | 12,5 %, 1 Client raus (vorher 32) |

- Eine Kopie kostet jetzt etwa **28 µs statt 50 µs** (E2 mit 60: 23 600 Kopien/s bei 67 % eines Kerns).
- 60 Leute in einem Channel mit 8 Sprechern gehen jetzt ohne Verlust; vorher war das die Grenze.
- 100 in einem Channel mit 8 Sprechern (40 000 Kopien/s) ist für einen Kern weiter zu viel. Dafür
  bräuchte es Schritt 3d: die Weiterleitung auf mehrere Kerne verteilen.
- Die Server-Kennzahl „Weiterleitung“ misst jetzt bis zum Senden am Ende eines Durchgangs, nicht nur
  bis zum Einreihen. Ihre Werte sind deshalb höher als vorher und nicht direkt vergleichbar.
- RAM stieg während der Läufe von 49 auf 80 MiB, im ersten Lauf ohne Änderung ebenso (47 → 64 MiB).
  Ob das wächst oder sich einpendelt, zeigt erst der Dauerlauf H.

### 21.12.2026, nach Schritt 3d (mehrere Kerne), Debian-Testserver

Probeweise eingesetzter Build: Ein Task liest den UDP-Socket und gibt jedes Datagramm an den Teil
(„Shard“) weiter, dem die Sitzung gehört; je Kern ein Teil, hier 4. Der Teil des Sprechers prüft das
Paket und legt fest, wer es hören darf; jeder Teil schickt es dann an seine eigenen Hörer. Je Szenario
2 Minuten, danach lief wieder 0.1.19.

| Szenario | Clients | 3a–c Median / p99 | 3d Median / p99 | 3a–c CPU | 3d CPU | fehlt 3d |
|---|---|---|---|---|---|---|
| B LAN-Party | 100 | 1,3 / 4,2 ms | 0,7 / 2,3 ms | 30 % | 45 % | 0 % |
| C Gruppenwechsel | 100 | 1,2 / 4,1 ms | 0,7 / 2,3 ms | 30 % | 47 % | 0 % |
| D2 12 gleichzeitig | 100 | 1,8 / 4,8 ms | 0,8 / 2,8 ms | 30 % | 48 % | 29,8 % (Slots) |
| E1 Ansage | 100 | 2,8 / 5,3 ms | 1,6 / 3,3 ms | 22 % | 31 % | 0 % |
| E2 alle in einem, 8 Sprecher | 60 | 3,7 / 12,4 ms | 1,5 / 5,4 ms | 67 % | 93 % | 0 % |
| **E2 alle in einem, 8 Sprecher** | **100** | 73 / 114 ms, 12,5 % fehlen | **2,3 / 9,4 ms** | 141 % | **142 %** | **0 %**, niemand raus |

- **100 Leute in einem Channel mit 8 Sprechern gehen jetzt ohne Verlust** (47 500 Kopien/s). Ein
  zweiter Lauf ergab dasselbe (2,0 / 9,9 ms, 151 % CPU). Damit sind die Ziele aus Schritt 2 erreicht.
- Die Verzögerung ist überall etwa halb so groß, weil die Teile gleichzeitig arbeiten.
- Die CPU-Summe steigt um gut ein Drittel: Jedes Paket geht an alle Teile, und das Weiterreichen
  zwischen den Threads kostet. Auf einem Rechner mit mehreren Kernen ist das gut angelegt.
- Kein Leck, keine falsche Quelle, keine doppelten Pakete; UDP-Fehler im Kernel 0. Gegenprobe lokal:
  Mit absichtlich eingebautem Fehler (jeder hört jeden Channel) meldete der Generator 38 873
  Pakete aus der falschen Gruppe.
- RAM blieb bei 49–61 MiB.

### 21.12.2026, mehr Slots je Hörer (12 und 16), Debian-Testserver

Derselbe Build mit mehreren Kernen, 100 Clients, je Szenario 2 Minuten; danach wieder 0.1.19. Die
Zahl der Slots handelt der Client aus (`--slots`), der Server nimmt bis 32 an und blieb unverändert.
Neu im Generator: Bei mehr als 8 Slots redet in E3 die ganze Runde mit so vielen Sprechern, wie jeder
Slots hat – der teuerste Fall.

| Szenario | 8 Slots | 12 Slots | 16 Slots |
|---|---|---|---|
| D1 offene Mikrofone (20er-Gruppe) | 1,2 % fehlen, 33 % CPU | 0 % fehlen, 33 % CPU | 0 % fehlen, 33 % CPU |
| D2 12 reden gleichzeitig (20er-Gruppe) | 0,8 / 2,8 ms, **29,8 % fehlen**, 48 % CPU | 1,0 / 3,4 ms, **0 % fehlen**, 60 % CPU | 1,0 / 3,2 ms, 0 % fehlen, 62 % CPU |
| E2 alle 100 in einem, 8 Sprecher | 2,3 / 9,4 ms, 142 % CPU | 3,0 / 11,4 ms, 142 % CPU | 2,1 / 10,5 ms, 151 % CPU |
| E3 alle 100 in einem, 12 Sprecher | – | 3,6 / 15,7 ms, 0 % fehlen, **201 % CPU** | – |
| E3 alle 100 in einem, 16 Sprecher | – | – | 3,1 / 19,2 ms, 0,01 % fehlen, **260 % CPU** |

- Mehr Slots kosten nur, wenn wirklich mehr als 8 gleichzeitig reden. Mit 8 Sprechern ändert sich
  nichts; in einer 20er-Gruppe mit 12 Sprechern hört jetzt jeder alle, für 12 Prozentpunkte CPU mehr.
- **12 Slots** gehen auch im schlimmsten Fall (100 in einem Channel, 12 reden dauernd, 71 000 Kopien/s)
  ohne Verlust, bei der Hälfte der 4 Kerne.
- **16 Slots** im schlimmsten Fall (95 000 Kopien/s): fast zwei Drittel der 4 Kerne, erste Spuren von
  Überlast – 70 Datagramme vom Kernel verworfen, 1021 Lücken, max 74 ms. Hörbar wäre das kaum, es ist
  aber die Grenze für diesen Rechner.
- RAM stieg über die beiden Läufe von 48 auf 76 MiB; wie in den Läufen vorher. Der Dauerlauf H soll
  zeigen, ob das wächst oder sich einpendelt.

### 21.12.2026, Szenario I (Bildschirm-Ton auf eigenen Plätzen), Debian-Testserver

100 Clients, 12 Slots. Mit eigenen Plätzen: I1 (20er-Gruppe, 2 Bildschirme mit Ton, 12 reden) und I2
(alle 100 in einem, 4 Bildschirme mit Ton, 12 reden) ohne Verlust, weder bei Stimmen noch beim
Bildschirm-Ton. Wie ältere Clients (`--screen-sound-among-voices`) fehlen 7,5 % bzw. 29,4 % der
Stimmen und 23,7 % bzw. 8,8 % des Bildschirm-Tons. Tabelle in
[screen-sound-plan.md](screen-sound-plan.md#7-ergebnisse).

Nebenbei gefunden: Die Regel in `.gitattributes`, die Migrationen mit LF auscheckt, erfasste die
Unterordner `sqlite/` und `postgres/` nicht. Unter Windows bekamen sie CRLF, und ein dort gebauter
Server hätte andere Prüfsummen als das Linux-Image, sodass jeder die Datenbank des anderen ablehnt.
Beim ersten Versuch mit dem Test-Build lehnte er deshalb die Datenbank ab und der Testserver war
etwa 20 Minuten nicht erreichbar, bis 0.1.19 wieder lief.

### 21.12.2026, lokal auf der VM (Windows, Server und Generator im selben Prozess)

Nur zur Probe des Generators: Server und Clients teilen sich die CPU. Die Zahlen sagen nichts über
den Testserver.

| Szenario (100 Clients, je 20 s) | Verzögerung Median / p99 | fehlt | Weiterleitung p99 (Server) | Fehler |
|---|---|---|---|---|
| B LAN-Party (20 + 8 × 10) | 0,5 / 1,3 ms | 0 % | ≤ 1 ms | keine |
| C Gruppenwechsel | 0,4 / 1,1 ms | 0 % | ≤ 1 ms | keine |
| E1 alle in einem Channel, 1 Sprecher | 1,3 / 2,6 ms | 0 % | ≤ 5 ms | keine |
| E2 alle in einem Channel, 8 Sprecher | 5,0 / 14,4 ms | 0 % | ≤ 5 ms | keine |
| F Kommen und Gehen | 0,4 / 1,3 ms | 0 % | ≤ 1 ms | keine |

Mit 20 Clients: D2 (12 gleichzeitig) 29,8 % fehlen, genau die Pakete, die der Server als „ohne Slot“
zählt. Anmeldung von 100 Clients: 2,8 s.

Erste Bestätigung von 3.1 im LAN-Plan: Im Grenzfall E2 braucht der Server für die 99 Kopien eines
Pakets 2–5 ms, also 20–50 µs je Kopie. Ob das auf dem Testserver auch so ist, zeigt der erste Lauf
dort.
