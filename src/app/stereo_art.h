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
#include <deque>

#include "sound_pictures.h"

class StereoArt : public QQuickPaintedItem {
	Q_OBJECT
	QML_ELEMENT
	Q_PROPERTY(SoundPictures* sound READ sound WRITE setSound NOTIFY soundChanged)
	Q_PROPERTY(int picture READ picture WRITE setPicture NOTIFY pictureChanged)
public:
	enum Picture { Soundstage, Resonance, Constellation, Vinyl };
	Q_ENUM(Picture)
	explicit StereoArt(QQuickItem* parent = nullptr);
	SoundPictures* sound() const { return sound_; }
	void setSound(SoundPictures* sound);
	int picture() const { return picture_; }
	void setPicture(int picture);
	void paint(QPainter* painter) override;

	static constexpr int kStrings = 60;
	// For the tests: how far each string rings (0..1).
	const std::array<float, kStrings>& strings() const { return amp_; }
	// For the tests: how much each note is held (0..1).
	const std::array<float, SoundPictures::kNotes>& held() const { return held_; }

signals:
	void soundChanged();
	void pictureChanged();

private:
	void capture();
	void clear();
	void soundstage(double dt);
	void resonance(double dt);
	void constellation(double dt);
	void vinyl(double dt);
	void paintConstellation(QPainter* painter);
	void paintStage(QPainter* painter);
	void paintVinyl(QPainter* painter);
	void paintStrings(QPainter* painter);

	QPointer<SoundPictures> sound_;
	int picture_ = Soundstage;
	quint64 stretch_ = 0;
	double at_ = 0;

	// Fixed artwork, cached only for the loaded picture.
	QImage plate_;
	struct Band { float pan, strength; };
	struct Trace { double time; std::array<Band, SoundPictures::kBands> bands; };
	std::deque<Trace> trails_;
	std::array<float, SoundPictures::kBands> pan_{}, seen_{};
	// Resonance: each string's ring, its band's level and the level it has had lately.
	std::array<float, kStrings> amp_{}, level_{}, lately_{};
	// Constellation: how bright each note is now, and how long it has been held.
	std::array<float, SoundPictures::kNotes> glow_{}, held_{};
	// Vinyl: two bands per groove on each half of the record.
	static constexpr int grooves = SoundPictures::kBands / 2;
	std::array<float, grooves> reflection_[2]{};
};
