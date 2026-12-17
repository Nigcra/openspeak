# Icons für Channels – Fortschritt

Ziel: Im Webinterface ein Icon für einen Channel suchen oder einfügen, und alle sehen es im
Windows-Client. Alles ohne Konto, API-Key und Zahlung.

## Schritt 1: Grundlage

- [x] Protokoll: Feld `icon` am Channel, `get_channel_icons` und `channel_icon`
- [x] Server: Tabelle und Migration, Setzen und Entfernen mit Prüfung und Audit-Log
- [x] Server: Icons in Sicherung und Wiederherstellung
- [x] Server: API `PUT`/`DELETE /channels/{id}/icon` und `GET /icons/{hash}`
- [x] Server: Tests
- [x] Client: Icons laden, zwischenspeichern und im Channelbaum zeigen
- [x] Client: Tests
- [x] Web: Icon-Dialog mit Datei, Drag & Drop, Strg+V und Google-Button
- [x] Web: Ausschnitt wählen (Zoom und Verschieben), Icon in der Channel-Liste

## Schritt 2: Suche

- [x] Server: Suche bei Iconify, Steam und Wikimedia, Bilder nur von deren Adressen
- [x] Web: Suchfeld mit Treffern als Symbole, Spiele und Bilder, Farbe für Symbole
- [x] Suche mit den echten Diensten ausprobiert

## Abschluss

- [x] Web: Tests im Browser, deutsche Texte
- [x] Doku (API, Protokoll) und CHANGELOG
- [x] Alle Tests auf Server, Web und Client grün
- [x] Gespeichert und zu GitHub übertragen

## Noch offen

- [ ] Neue Version veröffentlichen (Server und Client)
- [ ] Testserver aktualisieren
- [ ] Von Hand ausprobieren: Bild aus Google Bilder kopieren und mit Strg+V einfügen
