# Plan: Eigene Plätze für den Ton geteilter Bildschirme

Stand: 21.12.2026, nach 0.1.19. Gehört zum [LAN-Plan](lan-voice-plan.md), Schritt 4.

## 1. Ziel

Der Ton eines geteilten Bildschirms soll keinen der Plätze belegen, auf denen Stimmen ankommen.
Wer 12 Sprecher gleichzeitig hören kann, hört 12 Stimmen, egal wie viele Bildschirme mit Ton er
gerade ansieht. Umgekehrt verdrängen viele Sprecher den Bildschirm-Ton nicht mehr.

Webcams sind davon nicht betroffen: Sie haben keinen eigenen Ton, die Stimme kommt über das
Mikrofon.

## 2. Wie es heute ist

- Der Client handelt beim Verbinden eine feste Zahl Empfangs-Plätze aus. Bisher immer 8; seit dieser
  Version wählbar 8, 12 oder 16, Standard 12 (Einstellungen → Stimme → „Andere hören“). Der Server
  nimmt bis 32 an.
- Der Server verteilt auf diese Plätze, was gerade zu hören ist: Stimmen, Geflüstertes, Bots und den
  Ton geteilter Bildschirme. Jede Quelle bekommt für die Dauer einen freien Platz
  (`server/crates/media/src/slots.rs`); ein Platz, der 300 ms still war, geht an die nächste Quelle.
- Bildschirm-Ton ist anders als eine Stimme: Er läuft dauernd, solange jemand teilt und Ton
  mitschickt (Spiel, Video, Musik). Er hält seinen Platz also so lange fest, wie man zusieht.
- Man kann bis zu 4 Bildschirme gleichzeitig ansehen (`MAX_WATCHED`). Mit 4 Bildschirmen mit Ton
  bleiben von 12 Plätzen 8 für Stimmen, von 8 Plätzen nur 4.
- Andersherum: Reden schon so viele, wie Plätze da sind, bekommt ein neu angesehener Bildschirm
  keinen Ton, bis jemand 300 ms schweigt.
- Der Client erkennt Bildschirm-Ton am zweiten CSRC (`SCREEN_SOUND`) und regelt ihn mit der eigenen
  Lautstärke je Bildschirm. Daran ändert sich nichts.

## 3. Lösung

Eigene Empfangs-Plätze nur für Bildschirm-Ton, so viele wie Bildschirme gleichzeitig angesehen werden
können: 4. Sie werden einmal beim Verbinden ausgehandelt wie die Sprach-Plätze; ein Bildschirm, der
angesehen wird, bekommt einen davon. Da es nie mehr angesehene Bildschirme als diese Plätze gibt, muss
dort nie jemand warten.

### 3.1 Protokoll

- `welcome` bekommt ein neues Feld `screen_sound_slots` (Zahl, hier 4). Fehlt es (alter Server), ist
  es 0.
- Der Client fügt die neuen Abschnitte nur hinzu, wenn der Server sie ankündigt. Sie stehen im
  Angebot hinter den Sprach-Plätzen und heißen `screenin0` bis `screenin3`. Am Namen (Mid) erkennt der
  Server sie; Sprach-Plätze heißen weiter `slot0` usw.
- Keine neue Protokollversion nötig: Das Feld ist optional, und ohne die neuen Abschnitte bleibt
  alles wie bisher.

| Server | Client | Ergebnis |
|---|---|---|
| neu | neu | Bildschirm-Ton auf eigenen Plätzen |
| neu | alt | Server legt den Bildschirm-Ton wie bisher auf die Sprach-Plätze |
| alt | neu | Server kündigt nichts an, Client bietet keine neuen Abschnitte an: wie bisher |

### 3.2 Server

- `Peer` bekommt eine zweite `SlotMap` mit eigenen Mids für Bildschirm-Ton. `drive_peer` sortiert
  ausgehandelte Audio-Abschnitte nach ihrem Mid ein (`screenin…` dorthin, alles andere wie bisher).
- `play()` legt Bildschirm-Ton (`Audience::Watchers`) auf diese Plätze, wenn der Hörer welche hat,
  sonst wie bisher auf die Sprach-Plätze.
- Eigene Kennzahl „Bildschirm-Ton ohne Platz“, damit man sieht, wenn doch etwas fehlt.
- Tests in `slots.rs` und in den Medientests des Servers: Ein Hörer sieht 2 Bildschirme mit Ton,
  während 12 reden. Er bekommt alle 12 Stimmen und beide Bildschirm-Töne; ein alter Client ohne die
  neuen Abschnitte bekommt wie bisher, was auf seine Plätze passt.

### 3.3 Client

- `AudioEngine` bekommt 4 eigene Empfangs-Puffer für Bildschirm-Ton
  (`receiveScreenSound(platz, paket)`) neben denen für Stimmen. Gemischt wird alles zusammen wie
  bisher, die Lautstärke je Bildschirm gilt weiter.
- `Session` fügt die Abschnitte `screenin0…3` hinzu, wenn `welcome` sie ankündigt, und leitet ihre
  Pakete an die neuen Puffer.
- Prüfen, ob der Bildschirm-Ton heute irgendwo als „spricht gerade“ zählt (`speakers()`, Anzeige in
  der Liste). Wenn ja: auf den eigenen Plätzen nicht mehr.
- Die Verbindungsanzeige zählt Bildschirm-Ton weiter mit, aber getrennt ausweisbar.

### 3.4 Lastgenerator

- Die simulierten Clients handeln die neuen Abschnitte aus, wenn der Server sie ankündigt.
- Neues Szenario: 20 in einem Channel, 2 teilen ihren Bildschirm mit Ton, alle sehen beide an, und
  12 reden gleichzeitig. Erwartet: mit 12 Plätzen 0 % fehlende Stimmen und 0 % fehlender
  Bildschirm-Ton (heute fehlen dabei 2 der 12 Stimmen).
- Grenzfall auf dem Testserver: 100 in einem Channel, 12 Sprecher, 4 Bildschirme mit Ton, alle sehen
  alle 4 an. Das sind bis zu 16 Kopien je Hörer, wie E3 mit 16 Plätzen (2,6 von 4 Kernen).

## 4. Schritte

1. Protokoll-Feld und Server-Teil mit Tests. Alte Clients müssen unverändert funktionieren.
2. Client-Teil mit Tests, gegen den neuen und gegen einen alten Server (0.1.19) geprüft.
3. Lastgenerator erweitern, lokal und auf dem Testserver messen, Ergebnisse hier eintragen.
4. Echter Test durch dich: zwei PCs, einer teilt den Bildschirm mit Ton (z. B. ein Video), der andere
   sieht zu, während im Channel mehrere reden.
5. Freigabe als neue Version (Server und Client).

## 5. Aufwand

Mittel. Die meiste Arbeit steckt im Client (Session und AudioEngine) und in den Tests; der Server-Teil
ist klein, weil die Platzverwaltung schon für beliebige Quellen gebaut ist.

## 6. Offene Fragen

- Sollen Musik-Bots auch eigene Plätze bekommen? Sie senden heute wie eine Stimme und laufen oft
  dauernd. Vorschlag: nicht in diesem Schritt; erst ansehen, wenn es stört.
- 4 Plätze für Bildschirm-Ton (so viele, wie man ansehen kann) oder weniger? Vorschlag: 4, weil sonst
  wieder jemand warten müsste. Sie kosten nur, wenn wirklich so viele Bildschirme mit Ton laufen.
