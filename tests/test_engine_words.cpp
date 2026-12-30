// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// What the engine says in the bar, in the window's languages (src/app/engine_words.h). The sentences there are the engine's
// own once more, so these tests read the engine's sources beside them: a sentence changed on one side only fails here.
#include "app/engine_words.h"
#include "app/languages.h"

#include <gtest/gtest.h>

#include <QDir>
#include <QFile>
#include <QRegularExpression>
#include <QSet>

#include <algorithm>
#include <chrono>

namespace {

struct InLanguage {
	Languages languages{QStringLiteral("en")};
	~InLanguage() { languages.choose(QStringLiteral("en")); }
};

QString without_comments(QString code) {
	static const QRegularExpression line(QStringLiteral("^\\s*(//|#).*$"), QRegularExpression::MultilineOption), behind(QStringLiteral("\\s//[^\"\\n]*$"), QRegularExpression::MultilineOption);
	static const QRegularExpression broken(QStringLiteral("\"\\s*\\n\\s*\""));       // a literal in two pieces
	return code.remove(line).remove(behind).remove(broken);
}

QString source(const QString& name) {
	QFile f(QStringLiteral(ARIETTA_SOURCE_DIR "/src/") + name);
	EXPECT_TRUE(f.open(QIODevice::ReadOnly)) << qPrintable(name);
	return without_comments(QString::fromUtf8(f.readAll()));
}

QStringList literals(const QString& code) {
	static const QRegularExpression literal(QStringLiteral("\"((?:\\\\.|[^\"\\\\\\n])*)\""));
	QStringList all;
	for (auto it = literal.globalMatch(code); it.hasNext();) all << it.next().captured(1).replace(QStringLiteral("\\\""), QStringLiteral("\""));
	return all;
}

QSet<QString> places(const QString& text) {
	static const QRegularExpression place(QStringLiteral("%\\d"));
	QSet<QString> all;
	for (auto it = place.globalMatch(text); it.hasNext();) all << it.next().captured();
	return all;
}

QStringList own_words(const QString& sentence) { return sentence.split(QRegularExpression(QStringLiteral("%\\d"))); }

}  // namespace

TEST(EngineWords, EverySentenceIsSaidInEveryLanguage) {
	InLanguage in;
	const QStringList all = EngineWords::known();
	EXPECT_EQ(QSet<QString>(all.begin(), all.end()).size(), all.size()) << "one of them is there twice";
	for (const char* language : {"de", "hr"}) {
		in.languages.choose(QString::fromLatin1(language));
		for (const QString& english : all) {
			const QString words = QCoreApplication::translate("EngineWords", english.toUtf8().constData());
			EXPECT_EQ(places(words), places(english)) << language << ": " << qPrintable(english);
			if (english != QLatin1String("the crossfeed")) EXPECT_NE(words, english) << language;
			// With a number put in at every place, that very sentence is found, and none of its places is left.
			QString said = english, expected = words;
			for (int i = 1; i <= 4; ++i) {
				const QString place = QStringLiteral("%%1").arg(i), what = QStringLiteral("70%1").arg(i);
				said.replace(place, what), expected.replace(place, what);
			}
			EXPECT_EQ(EngineWords::of(said).toLower().toStdString(), expected.toLower().toStdString()) << language << ": " << qPrintable(english);
		}
	}
}

TEST(EngineWords, WhatIsPutInIsSaidInItsPlace) {
	InLanguage in;
	struct { const char *english, *german, *croatian; } said[] = {
	    {"output failed: the device is gone (unplugged or switched off?)",
	     "Ausgabe fehlgeschlagen: Das Gerät ist nicht mehr verfügbar. Wurde es getrennt oder ausgeschaltet?",
	     "Izlaz je zakazao: Uređaj više nije dostupan. Je li iskopčan ili isključen?"},
	    {"the sound system runs at 48.0 kHz and would resample this 44.1 kHz audio; Arietta does it instead, with its own filter",
	     "Das Audiosystem arbeitet mit 48 kHz und würde die Abtastrate von 44,1 kHz daran anpassen. Arietta übernimmt diese Umwandlung mit ihrem eigenen Filter",
	     "Zvučni sustav radi na 48 kHz pa bi promijenio izvornu frekvenciju uzorkovanja od 44,1 kHz. Arietta tu promjenu obavlja vlastitim filtrom"},
	    // A file's name in front, whatever is in it, and two reports in one.
	    {"01: Song; two.flac: 12 sample(s) went above full scale after resampling; 3 sample(s) went above full scale behind the equaliser",
	     "01: Song; two.flac: Samples über Vollaussteuerung nach der Abtastratenwandlung: 12; Samples über Vollaussteuerung: 3. Gemessen nach der Verarbeitungsstufe „Equalizer“",
	     "01: Song; two.flac: broj uzoraka iznad pune skale nakon promjene frekvencije uzorkovanja: 12; Broj uzoraka iznad pune skale: 3. Mjereno nakon sljedeće faze obrade: ekvilizator"},
	    {"the equaliser, the mono mix and the crossfeed are on and work on PCM only: converting DSD to PCM meanwhile",
	     "Aktiv: Equalizer, Mono-Mischung und Crossfeed. Diese Funktionen erfordern PCM. Solange sie aktiv sind, wandelt Arietta DSD in PCM um",
	     "Uključeno: ekvilizator, miješanje u mono i crossfeed. Te funkcije zahtijevaju PCM. Dok su uključene, Arietta pretvara DSD u PCM"},
	    // "5.1" is no number, and a name that looks like a place stays a name.
	    {"this output has no loudspeakers for all the channels of this audio (5.1); Arietta mixes it down to stereo itself",
	     "Für die Kanalbelegung dieser Aufnahme (5.1) stehen an diesem Ausgang nicht genügend passende Lautsprecher zur Verfügung. Arietta mischt die Kanäle selbst auf folgendes Format herunter: stereo",
	     "Na ovom izlazu nema odgovarajućih zvučnika za sve kanale snimke (5.1). Arietta sama smanjuje broj kanala miješanjem. Ciljni raspored kanala: stereo"},
	    // Names stay as they are, whatever is in them: colons, a sentence of these, a stage, a number, a small letter.
	    {"cannot open /tmp/Act I: Finale.flac: No such file or directory",
	     "/tmp/Act I: Finale.flac lässt sich nicht öffnen: die Datei oder der Ordner fehlt",
	     "/tmp/Act I: Finale.flac se ne može otvoriti: datoteka ili mapa ne postoji"},
	    {"cannot open Room cannot be reached: Permission denied",
	     "Room cannot be reached lässt sich nicht öffnen: keine Berechtigung",
	     "Room cannot be reached se ne može otvoriti: nema dopuštenja"},
	    {"cannot open the equaliser: Permission denied",
	     "the equaliser lässt sich nicht öffnen: keine Berechtigung",
	     "the equaliser se ne može otvoriti: nema dopuštenja"},
	    {"cannot open 0048.0 kHz: Permission denied",
	     "0048.0 kHz lässt sich nicht öffnen: keine Berechtigung",
	     "0048.0 kHz se ne može otvoriti: nema dopuštenja"},
	    {"cannot open arietta.flac: Permission denied",
	     "arietta.flac lässt sich nicht öffnen: keine Berechtigung",
	     "arietta.flac se ne može otvoriti: nema dopuštenja"},
	    {"no playable audio stream: a.flac",
	     "Kein abspielbarer Audiodatenstrom: a.flac",
	     "Nema zvučnog toka koji se može reproducirati: a.flac"},
	    {"cannot read Song.flac: 1 sample(s) went above full scale after resampling",
	     "cannot read Song.flac: Samples über Vollaussteuerung nach der Abtastratenwandlung: 1",
	     "cannot read Song.flac: broj uzoraka iznad pune skale nakon promjene frekvencije uzorkovanja: 1"},
	    {": Intro.flac: 3 sample(s) went above full scale after resampling",
	     ": Intro.flac: Samples über Vollaussteuerung nach der Abtastratenwandlung: 3",
	     ": Intro.flac: broj uzoraka iznad pune skale nakon promjene frekvencije uzorkovanja: 3"},
	    {"Song: Part: Take: Mix: Dub: unsupported sample format",
	     "Song: Part: Take: Mix: Dub: dieses Sample-Format wird nicht unterstützt",
	     "Song: Part: Take: Mix: Dub: format uzoraka nije podržan"},
	    {"Song.flac: 3 piece(s) of audio are damaged or missing (skipped or played as silence)",
	     "Song.flac: Anzahl der beschädigten oder fehlenden Audioabschnitte, die übersprungen oder durch Stille ersetzt wurden: 3",
	     "Song.flac: Broj oštećenih ili izgubljenih dijelova snimke koje je Arietta preskočila ili zamijenila tišinom: 3"},
	    {"cannot open decoder (Invalid data found when processing input): /a/file.aac",
	     "Der Decoder lässt sich nicht öffnen (Beim Verarbeiten der Eingabe wurden ungültige Daten gefunden): /a/file.aac",
	     "Dekoder se ne može otvoriti (Pri obradi ulaznih podataka pronađeni su neispravni podaci): /a/file.aac"},
	    {"decoding failed: Invalid data found when processing input: song.flac",
	     "Decodieren fehlgeschlagen: Beim Verarbeiten der Eingabe wurden ungültige Daten gefunden: song.flac",
	     "Dekodiranje nije uspjelo: Pri obradi ulaznih podataka pronađeni su neispravni podaci: song.flac"},
	    {"no audio could be decoded: a.flac: a.flac",
	     "Es konnten keine Audiodaten decodiert werden: a.flac: a.flac",
	     "Nije bilo moguće dekodirati zvučne podatke: a.flac: a.flac"},
	    // Two reasons, a list of what was sent, and what an answer holds in brackets.
	    {"this output does not take native DSD now (the device DAC does not take native DSD; and DSD over PCM: it is allowed for another output, not for \"Desk\"); converting DSD to PCM instead",
	     "Dieser Ausgang akzeptiert derzeit kein natives DSD (Das Gerät „DAC“ unterstützt kein natives DSD; und DSD über PCM: DSD über PCM ist für einen anderen Ausgang freigegeben, nicht für „Desk“). Arietta wandelt DSD stattdessen in PCM um",
	     "Ovaj izlaz sada ne prima izvorni DSD (uređaj DAC ne prima izvorni DSD; a DSD preko PCM-a: Prijenos DSD-a preko PCM-a dopušten je za drugi izlaz, a ne za „Desk“); umjesto toga DSD se pretvara u PCM"},
	    {"Song: the device hw:0 is in use by another program; DSD over PCM is not possible either: the device hw:0 is in use by another program",
	     "Song: das Gerät hw:0 wird von einem anderen Programm benutzt; auch DSD über PCM ist nicht möglich: das Gerät hw:0 wird von einem anderen Programm benutzt",
	     "Song: drugi program već koristi uređaj „hw:0“; ni DSD preko PCM-a nije moguć: drugi program već koristi uređaj „hw:0“"},
	    {"Song: the ASIO® driver takes no native DSD; and DSD over PCM: the ASIO® driver does not take the carrier of DSD over PCM (176.4 kHz)",
	     "Song: Der ASIO®-Treiber unterstützt kein natives DSD; und DSD über PCM: Der ASIO®-Treiber unterstützt das für DSD über PCM erforderliche PCM-Format nicht (176,4 kHz)",
	     "Song: Upravljački program za ASIO® ne podržava izvorni DSD; a DSD preko PCM-a: Upravljački program za ASIO® ne podržava format PCM potreban za prijenos DSD-a preko PCM-a (176,4 kHz)"},
	    {"Song: TV did not take what it was sent (WAV, 48 kHz, 16 bits): it did not load it (LOAD_FAILED)",
	     "Song: TV hat die gesendeten Daten nicht angenommen (WAV, 48 kHz, 16 Bit): Das Gerät hat den Inhalt nicht geladen (LOAD_FAILED)",
	     "Song: Uređaj „TV“ nije prihvatio poslane podatke (WAV, 48 kHz, 16 bita): Uređaj nije učitao sadržaj (LOAD_FAILED)"},
	    {"Song: Room said no to a stream of Apple Lossless (44.1 kHz, 16 bits) (415 Unsupported Media Type)",
	     "Song: Ablehnung durch „Room“ (415 Unsupported Media Type). Vorgang: Datenstrom im Format Apple Lossless (44,1 kHz, 16 Bit)",
	     "Song: Uređaj „Room“ odbio je zahtjev (415 Unsupported Media Type). Radnja: tok u formatu Apple Lossless (44,1 kHz, 16 bita)"},
	    {"output failed: Room has got no further for 1.5 seconds (bare samples, 44.1 kHz, 16 bits)",
	     "Ausgabe fehlgeschlagen: Bei Room stockt die Wiedergabe seit 1,5 s (bloße Samples, 44,1 kHz, 16 Bit)",
	     "Izlaz je zakazao: Na uređaju „Room“ reprodukcija stoji već 1,5 s (sami uzorci, 44,1 kHz, 16 bita)"},
	    {"cannot open %2 %1.flac: No such file or directory",
	     "%2 %1.flac lässt sich nicht öffnen: die Datei oder der Ordner fehlt",
	     "%2 %1.flac se ne može otvoriti: datoteka ili mapa ne postoji"},
	    {"Example TV stopped after 7 seconds (WAV, 176.4 kHz, 24 bits): at its own controls, or because it cannot play that. Paused here, and \"play\" goes on from this place, with nothing above 48 kHz and 16 bits",
	     "Die Wiedergabe auf dem Gerät „Example TV“ endete nach 7 s (WAV, 176,4 kHz, 24 Bit). Entweder wurde sie dort gestoppt oder das Gerät unterstützt das Format nicht. Arietta hat pausiert. Mit „Wiedergabe“ fahren Sie an dieser Stelle fort, mit höchstens 48 kHz und 16 Bit",
	     "Reprodukcija na uređaju „Example TV“ prestala je nakon 7 s (WAV, 176,4 kHz, 24 bita). Zaustavljena je na uređaju ili uređaj ne može reproducirati taj format. Arietta je pauzirala reprodukciju. Odaberite „Reproduciraj“ za nastavak s ovog mjesta, s najviše 48 kHz i 16 bita"},
	    // An end put in once, whose name is whose, and reasons with colons of their own.
	    {"the ASIO® driver “DAC” asked to be opened again (its settings were changed?); carrying on another way",
	     "Der ASIO®-Treiber „DAC“ verlangte, neu geöffnet zu werden. Wurden seine Einstellungen geändert? Die Wiedergabe wird auf andere Weise fortgesetzt",
	     "Upravljački program za ASIO® pod nazivom „DAC“ zatražio je ponovno otvaranje. Jesu li mu promijenjene postavke? Reprodukcija se nastavlja na drugi način"},
	    {"Song: native DSD needs DAC to itself, and Browser and Mixer have a stream open on it",
	     "Song: Natives DSD erfordert alleinigen Zugriff auf DAC. Zurzeit greifen folgende Programme darauf zu: Browser und Mixer",
	     "Song: Za izvorni DSD potreban je isključiv pristup uređaju (DAC). Trenutačno ga koriste: Browser i Mixer"},
	    {"Song: target not found — no free native-DSD output. Something else is connected to the DAC (another app playing or holding a stream open, an EQ filter), or the output does not support DSD",
	     "Song: Ziel nicht gefunden. Kein Ausgang für natives DSD ist frei. Entweder nutzt ein anderes Programm oder ein Equalizer den DAC oder der Ausgang unterstützt kein DSD",
	     "Song: odredište nije pronađeno. Nema slobodnog izlaza za izvorni DSD. DAC koristi drugi program ili ekvilizator ili izlaz ne podržava DSD"},
	    {"the output now takes DSD another way (DSD_U16_LE, LSB first before, DSD_U16_BE now); carrying on another way",
	     "Das Datenformat für DSD an diesem Ausgang hat sich geändert (bisher DSD_U16_LE, LSB zuerst, jetzt DSD_U16_BE). Die Wiedergabe wird auf andere Weise fortgesetzt",
	     "Promijenio se format podataka DSD-a na ovom izlazu (prije DSD_U16_LE, najprije LSB, sada DSD_U16_BE). Reprodukcija se nastavlja na drugi način"},
	    {"this output does not take the DTS stream as it is now (a coded stream is handed to a receiver only directly, not through the sound system); decoding it here instead",
	     "Dieser Ausgang akzeptiert den unveränderten DTS-Datenstrom derzeit nicht (Datenströme für den Receiver lassen sich nur direkt übertragen, nicht über das Audiosystem). Arietta decodiert ihn deshalb selbst",
	     "Ovaj izlaz trenutačno ne prihvaća neizmijenjeni tok u formatu DTS (Tok se prijamniku može slati samo izravno, a ne preko zvučnog sustava). Arietta ga zato sama dekodira"},
	    {"Song: the endpoint at 192.168.1.20: it is an endpoint of an older release than this Arietta, and the two do not play together: put this release on its computer too",
	     "Song: der Endpunkt unter 192.168.1.20: Dort läuft eine ältere Version, die mit dieser Arietta-Version nicht zusammenarbeitet. Installieren Sie auf jenem Computer dieselbe Version",
	     "Song: krajnja točka na adresi 192.168.1.20: Ondje je starija verzija, koja ne radi s ovom verzijom Ariette. Na to računalo instalirajte istu verziju"},
	    {"Song: TV cannot be reached (the connection to it was lost). If it stays that way, switch it off and on: its network part may have stopped",
	     "Song: Das Gerät „TV“ ist nicht erreichbar (Verbindung unterbrochen). Falls das Problem anhält, schalten Sie das Gerät aus und wieder ein. Möglicherweise reagiert das Netzwerkmodul nicht mehr",
	     "Song: Uređaj „TV“ nije dostupan (veza je prekinuta). Ako se problem nastavi, isključite uređaj pa ga ponovno uključite. Mrežni modul možda više ne reagira"},
	    {"Song: TV did not take what it was sent (WAV, 48 kHz, 16 bits): it did not start its media player (LAUNCH_ERROR: BUSY)",
	     "Song: TV hat die gesendeten Daten nicht angenommen (WAV, 48 kHz, 16 Bit): Der Medienplayer des Geräts wurde nicht gestartet (LAUNCH_ERROR: BUSY)",
	     "Song: Uređaj „TV“ nije prihvatio poslane podatke (WAV, 48 kHz, 16 bita): Program za reprodukciju na uređaju nije se pokrenuo (LAUNCH_ERROR: BUSY)"},
	    {"Song: the device lists 48.0 kHz and refuses it when it is set (No such device or address): its clock is not valid at that rate (set to an outside clock that is not there?)",
	     "Song: Das Gerät meldet Unterstützung für 48 kHz, lehnt diese Abtastrate beim Einstellen aber ab (Gerät oder Adresse nicht vorhanden). Der Gerätetakt ist bei dieser Abtastrate ungültig. Ist eine externe Taktquelle eingestellt, die kein Signal liefert?",
	     "Song: Uređaj navodi da podržava 48 kHz, ali odbija tu frekvenciju uzorkovanja pri postavljanju (uređaj ili adresa ne postoji). Takt uređaja nije valjan pri toj frekvenciji uzorkovanja. Je li odabran vanjski izvor takta koji ne šalje signal?"},
	    {"this file is named .wav, but holds no audio that can be told for certain (at a guess dts, which is what damaged data often looks like): bad.wav",
	     "Die Endung dieser Datei lautet .wav, ihr Audioinhalt lässt sich aber nicht sicher erkennen (vermutlich dts, wie oft bei beschädigten Daten): bad.wav",
	     "Nastavak ove datoteke je .wav, ali njezin zvučni sadržaj nije moguće pouzdano prepoznati (možda dts, što je često kod oštećenih podataka): bad.wav"},
	    {"Song: the device does not take 24 bits in 6 channels at 96.0 kHz",
	     "Song: Das Gerät unterstützt diese Kombination nicht: 24 Bit, Kanäle: 6, 96 kHz",
	     "Song: Uređaj ne podržava ovu kombinaciju: 24 bita, broj kanala: 6, 96 kHz"},
	    {"Song: Room said no to being introduced (auth-setup) (400 Bad Request)",
	     "Song: Ablehnung durch „Room“ (400 Bad Request). Vorgang: Einrichtung der Authentifizierung (auth-setup)",
	     "Song: Uređaj „Room“ odbio je zahtjev (400 Bad Request). Radnja: postavljanje autentifikacije (auth-setup)"},
	};
	for (const auto& s : said) {
		in.languages.choose(QStringLiteral("en"));
		EXPECT_EQ(EngineWords::of(QString::fromUtf8(s.english)).toStdString(), s.english);
		in.languages.choose(QStringLiteral("de"));
		EXPECT_EQ(EngineWords::of(QString::fromUtf8(s.english)).toStdString(), s.german);
		in.languages.choose(QStringLiteral("hr"));
		EXPECT_EQ(EngineWords::of(QString::fromUtf8(s.english)).toStdString(), s.croatian);
	}
}

TEST(EngineWords, WhatIsNotKnownIsShownAsItCame) {
	InLanguage in;
	in.languages.choose(QStringLiteral("hr"));
	for (const char* said : {"", ": ", "; ", "%1", "something of a later release", "Song.flac: something of a later release", "12 sample(s) went above full scale after resampling; and something new"})
		EXPECT_EQ(EngineWords::of(QString::fromUtf8(said)).toStdString(), said);
	EXPECT_EQ(EngineWords::of(QString(100000, QLatin1Char(':'))).size(), 100000);
	// Whoever names a file chooses how many colons there are: none of them holds the window up.
	const auto begun = std::chrono::steady_clock::now();
	for (const QString& name : {QStringLiteral("a: ").repeated(490), QStringLiteral("decoder setup failed: ") + QStringLiteral("a: ").repeated(400), QStringLiteral("cannot open ").repeated(110), QStringLiteral("output failed: ").repeated(90),
	                            QStringLiteral("TV did not take what it was sent (").repeated(40) + QStringLiteral("x): y"), QStringLiteral("1 sample(s) went above full scale behind a; ").repeated(30)})
		EngineWords::of(name);
	EXPECT_LT(std::chrono::steady_clock::now() - begun, std::chrono::milliseconds(500));
}

// Every sentence here is made of what the engine's sources say.
TEST(EngineWords, NoSentenceIsLeftThatTheEngineDoesNotSay) {
	QString said;
	for (const QString& folder : {QStringLiteral("engine"), QStringLiteral("library")})
		for (const QString& name : QDir(QStringLiteral(ARIETTA_SOURCE_DIR "/src/") + folder).entryList({QStringLiteral("*.cpp"), QStringLiteral("*.h")}))
			said += literals(source(folder + QLatin1Char('/') + name)).join(QLatin1Char('\n')) + QLatin1Char('\n');
	// What the system and FFmpeg say.
	const QSet<QString> others{QStringLiteral("No such file or directory"), QStringLiteral("Permission denied"), QStringLiteral("Input/output error"), QStringLiteral("Invalid data found when processing input"),
	                           QStringLiteral("End of file"), QStringLiteral("Connection refused"), QStringLiteral("Connection reset by peer"), QStringLiteral("Connection timed out"), QStringLiteral("No route to host"),
	                           QStringLiteral("Network is unreachable"), QStringLiteral("No such device"), QStringLiteral("No such device or address"), QStringLiteral("target not found"), QStringLiteral("Device or resource busy"), QStringLiteral("Invalid argument"), QStringLiteral("Server returned 404 Not Found"),
	                           QStringLiteral("Server returned 403 Forbidden (access denied)"), QStringLiteral("Server returned 401 Unauthorized (authorization failed)"), QStringLiteral("Server returned 5XX Server Error reply")};
	for (const QString& sentence : EngineWords::known()) {
		if (others.contains(sentence)) continue;
		for (QString words : own_words(sentence)) {
			// (Put together there from a few pieces at the most: "... again" behind a name.)
			int pieces = 0;
			while (!words.isEmpty() && pieces < 5) {
				qsizetype n = words.size();
				while (n > 0 && !said.contains(words.left(n))) --n;
				if (n == 0) break;
				words.remove(0, n);
				++pieces;
			}
			EXPECT_TRUE(words.isEmpty()) << "not said in src/engine any more: " << qPrintable(sentence);
		}
	}
}

// And what the player and the outputs say is here.
TEST(EngineWords, WhatThePlayerAndTheOutputsSayIsKnown) {
	// Pieces of two words and more that are no sentences for the bar.
	const QSet<QString> not_said{
	    QStringLiteral("not levelled ("), QStringLiteral("no jump"), QStringLiteral(", LSB first"), QStringLiteral("the card's controls cannot be opened"),
	    QStringLiteral("the channel status of this output is the control numbered"), QStringLiteral("hw:CARD="), QStringLiteral("monitor:CARD="), QStringLiteral("a sound card"), QStringLiteral("through ALSA's mixer (dmix)"),
	    QStringLiteral("dsd-to-pcm"), QStringLiteral("to-dsd"), QStringLiteral("remote network device"), QStringLiteral("line level"), QStringLiteral("unknown digital passthrough"),
	    QStringLiteral("HDMI or DisplayPort (a screen or a receiver)"), QStringLiteral("not said"), QStringLiteral("Windows knows no sound output that is switched on and connected"),
	    QStringLiteral("It plays now, so it is not asked anything more.\\n"), QStringLiteral("; and DSD over PCM:"), QStringLiteral("other name"), QStringLiteral("bare samples"), QStringLiteral("WAV without a length"),
	    QStringLiteral("WAV as"), QStringLiteral("was asked no longer"), QStringLiteral("(with ufw: sudo ufw allow from"), QStringLiteral("to any port"), QStringLiteral("it was not waited for")};
	const QString all = EngineWords::known().join(QLatin1Char('\n'));
	QString pieces;
	for (const QString& sentence : EngineWords::known()) pieces += own_words(sentence).join(QLatin1Char('\n')) + QLatin1Char('\n');
	static const QRegularExpression says(QStringLiteral("\\b(notice|error|fail|refuse|no|say|not_this|nothing_heard|SourceError|set_error|on_notice|refusal|finish)\\(|"
	                                                    "\\b(why|note|what|words|there_words_|correction_left_out|channels_why|said|core|moved_words|error_)\\s*\\+?=[^=]|\\breturn\\b"));
	static const QRegularExpression two_words(QStringLiteral("[A-Za-z']{2,}[^A-Za-z']+[A-Za-z']{2,}"));
	int looked_at = 0;
	for (const char* name : {"player", "processor", "pw_output", "alsa_output", "wasapi_output", "asio_output", "upnp_output", "endpoint_output", "airplay", "radio", "server_track", "range_source"}) {
		const QString code = source(QStringLiteral("engine/%1.cpp").arg(QLatin1String(name)));
		for (auto it = says.globalMatch(code); it.hasNext();) {
			const qsizetype from = it.next().capturedStart(), end = code.indexOf(QStringLiteral(";\n"), from);
			for (const QString& literal : literals(code.mid(from, std::min<qsizetype>(end < 0 ? code.size() : end - from, 900)))) {
				QString words = literal.trimmed();
				if (words.startsWith(QStringLiteral("DLNA.")) || words.startsWith(QStringLiteral("audio/")) || !words.contains(two_words) || not_said.contains(words)) continue;
				++looked_at;
				if (words.startsWith(QStringLiteral(": "))) words.remove(0, 2);      // (behind the name of a file)
				EXPECT_TRUE(pieces.contains(words)) << name << ".cpp says something that src/app/engine_words.cpp does not know: \"" << qPrintable(words) << "\"";
			}
		}
	}
	EXPECT_GT(looked_at, 150);
}
