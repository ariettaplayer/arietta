// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Pictures of the sound (VisualsPage.qml, 16, 17, 19 and 20), drawn by the item the page's
// Loader makes for the one in view, as Vectorscope is:
//   Soundstage: each band where its balance puts it, bass at the bottom, treble at the top,
//     left to right as the channels share it; a short trail where it moves.
//   Resonance: a string for each band, low to high, set ringing by an attack, held by a
//     sustained note, dying away after it, the low strings slowest.
//   Constellation: every note in a place of its own on a spiral (the twelve notes of the octave
//     round it, an octave a turn), lit while heard; held notes a fifth, a fourth, a third or an
//     octave apart joined by fine lines, so that a chord is a shape.
//   Vinyl: stereo spectra reflected in the grooves of a stationary record.
//     Each channel lights its own side, from bass at the label to treble at the rim.
// The only clock is the position of the sound at the output: a pause holds the picture, a jump
// or another song clears it, and a steady sound leaves a still one.
#include <QImage>
#include <QPointer>
#include <QQuickPaintedItem>
#include <QtQml/qqmlregistration.h>

#include <array>
#include <cstdint>
#include <deque>
#include <memory>
#include <vector>

#include "sound_pictures.h"

class StereoArt : public QQuickPaintedItem {
	Q_OBJECT
	QML_ELEMENT
	Q_PROPERTY(SoundPictures* sound READ sound WRITE setSound NOTIFY soundChanged)
	Q_PROPERTY(int picture READ picture WRITE setPicture NOTIFY pictureChanged)
	// Constellation: the chord the held notes are, once it is sure and has stood for a moment:
	// its root (0 C ... 11 B, -1 none) and which kind (Chord).
	Q_PROPERTY(int chordRoot READ chordRoot NOTIFY chordChanged)
	Q_PROPERTY(int chordKind READ chordKind NOTIFY chordChanged)
public:
	enum Picture { Soundstage, Resonance, Constellation, Vinyl };
	Q_ENUM(Picture)
	enum Chord { Major, Minor, Seventh, MajorSeventh, MinorSeventh, Diminished };
	Q_ENUM(Chord)
	int chordRoot() const { return chord_ < 0 ? -1 : chord_ / 8; }
	int chordKind() const { return chord_ < 0 ? 0 : chord_ % 8; }
	explicit StereoArt(QQuickItem* parent = nullptr);
	SoundPictures* sound() const { return sound_; }
	void setSound(SoundPictures* sound);
	int picture() const { return picture_; }
	void setPicture(int picture);
	void paint(QPainter* painter) override;

	static constexpr int kStrings = 60;
	// For the tests: how far each string rings (0..1).
	const std::array<float, kStrings>& strings() const { return amp_; }
	// What of them is to be seen: how far each swings, how loud its band is, and how much it swings in two halves.
	const std::array<std::array<float, kStrings>, 3>& shown() const { return drawn_; }
	// For the tests: how much each note is held (0..1).
	const std::array<float, SoundPictures::kNotes>& held() const { return held_; }

	// Constellation: a note's place, in units of the picture's height from its middle.
	static QPointF place_of(double note);
	// What is drawn between the notes that are held: the strongest joins, and round a chord that is named its outline and the
	// lowest of its roots (-1: none).
	struct Shape {
		struct Join { float strength; int a, b; };
		std::vector<Join> joins;
		std::vector<QPointF> outline;
		int root = -1;
		float wash = 0;                       // how much of the light inside the outline there is, and its colour
		std::array<float, 3> tint{};
	};
	static constexpr size_t kMostJoins = 36;
	Shape shape() const;
	const std::array<float, SoundPictures::kNotes>& glows() const { return glow_; }

signals:
	void soundChanged();
	void pictureChanged();
	void chordChanged();

protected:
	void itemChange(ItemChange change, const ItemChangeData& value) override;

private:
	void capture();
	void show();
	void clear();
	void soundstage(double dt);
	void resonance(double dt);
	void constellation(double dt);
	int chord_of() const;                     // of the notes held now: root * 8 + kind, or -1
	void vinyl(double dt);
	void paintConstellation(QPainter* painter);
	void paintStage(QPainter* painter);
	void paintVinyl(QPainter* painter);
	void engrave(QImage& to);                 // the record as it is lit now
	void paintStrings(QPainter* painter);

	QPointer<SoundPictures> sound_;
	int picture_ = Soundstage;
	quint64 stretch_ = 0;
	double at_ = 0, top_ = 20000;             // (how high Soundstage reaches)

	// Fixed artwork, cached only for the loaded picture.
	QImage plate_, canvas_, next_;            // (`next_`: Vinyl's, before it is let through)
	std::vector<std::array<int, 3>> runs_;    // Resonance: where the plate has anything (row, from, to)
	std::shared_ptr<const struct Engraving> engraving_;
	std::vector<uint16_t> light_[2];
	struct Band { float pan, strength; };
	struct Trace { double time; std::array<Band, SoundPictures::kBands> bands; };
	std::deque<Trace> trails_;
	std::array<float, SoundPictures::kBands> pan_{}, seen_{};
	// Resonance: each string's ring, its band's level and the level it has had lately.
	// `pinch_`: for a moment after it is struck hard, how much it swings in two halves.
	std::array<float, kStrings> amp_{}, level_{}, lately_{}, pinch_{}, stroke_{};      // (`stroke_`: how hard its band was struck last, going)
	// How the strings would ring if nothing held them, and the light of that.
	std::array<float, kStrings> free_{}, over_{};               // (and how it still rings where that would flash)
	FlashLimit strings_limit_{kStrings, 1, 0.75f}, shown_limit_{kStrings, 1, 0.9f};
	std::vector<float> strings_light_ = std::vector<float>(kStrings);
	static constexpr int kInString = 5, kDownString = 12;
	FlashGate strings_gate_{kStrings * kInString, kDownString, FlashGate::Little};
	std::vector<float> strings_seen_ = std::vector<float>(size_t(kStrings * kInString * kDownString));
	void see_strings();
	std::array<std::array<float, kStrings>, 3> drawn_{};        // amp_, level_ and pinch_ as they were let through last
	// Constellation: how bright each note is now, and how long it has been held.
	std::array<float, SoundPictures::kNotes> glow_{}, held_{};
	int chord_ = -1, coming_ = -1;            // the one shown, and the one that stands to be
	double stood_ = 0;                        // for how long
	float wash_ = 0;                          // the light inside the chord's shape, its colour, and the root it had
	std::array<float, 3> tint_{};
	int root_ = 0;
	// Soundstage: the light of what is heard and was heard lately, a quarter of the picture each way.
	static constexpr int hazeWide = 320, hazeHigh = 180;
	std::vector<float> haze_;
	void light(QImage& to) const;             // it, on the scale
	// Vinyl: two bands per groove on each half of the record.
	static constexpr int grooves = SoundPictures::kBands / 2;
	std::array<float, grooves> reflection_[2]{};
	static constexpr int kPlaces = 48;
	FlashGate record_gate_{kPlaces, kPlaces, FlashGate::Much};
	std::vector<float> record_seen_ = std::vector<float>(kPlaces * kPlaces);
};
