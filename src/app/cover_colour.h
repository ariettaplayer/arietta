// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The window in the colour of the cover that plays (Theme.qml): which colour a cover has, and what a
// colour of the look becomes in it.
//
// A cover's colour is a tone: a direction in the colour plane of OKLab (the hue) with a length from 0
// (a cover without colour: black, white, grey) to 1 (a colourful one). It is the hue most of the cover is
// in and not the average of all, which is mud for most covers. The hue of Arietta's own red counts for
// less, so that the red that means something stays apart from the ground. Only the hue and that length
// are taken, never how bright the cover is: the grounds stay as dark (or light) as the look has them.
#include <QColor>
#include <QHash>
#include <QImage>
#include <QObject>
#include <QThreadPool>
#include <QVector3D>
#include <QtQml/qqmlregistration.h>

// x and y: the tone; z is not used (a type QML animates).
QVector3D tone_of(const QImage& cover);
// WCAG 2.2's contrast of two colours, 1 to 21.
double contrast_of(const QColor& one, const QColor& other);

// What Theme.qml makes its colours with.
class Tones : public QObject {
	Q_OBJECT
	QML_ELEMENT
	QML_SINGLETON
public:
	explicit Tones(QObject* parent = nullptr) : QObject(parent) {}
	// A colour of the look in that tone: at a tone's full length `lift` lighter (OKLab's lightness, 0 to 1)
	// and `colour` away from grey. Without a tone it is `plain`, to the bit.
	Q_INVOKABLE static QColor tinted(const QColor& plain, const QVector3D& tone, double lift, double colour);
	// `ink`, made lighter (or, on a light ground, darker) until it can be read on `ground` at that contrast.
	Q_INVOKABLE static QColor legible(const QColor& ink, const QColor& ground, double least);
};

// The tone of a picture, read from its file away from the window's thread. Kept for the covers of late.
class CoverColour : public QObject {
	Q_OBJECT
	QML_ELEMENT
	Q_PROPERTY(QString file READ file WRITE setFile NOTIFY fileChanged)     // "": no cover, no tone
	// Or an address the window shows pictures by ("image://cover/12?...", "image://server/..."), asked of the
	// engine's own provider in the size of a small tile; "": none.
	Q_PROPERTY(QString picture READ picture WRITE setPicture NOTIFY pictureChanged)
	Q_PROPERTY(QVector3D tone READ tone NOTIFY toneChanged)                 // that of the cover before until the new one is known
	Q_PROPERTY(bool known READ known NOTIFY toneChanged)                    // `tone` is that of the picture named now
public:
	explicit CoverColour(QObject* parent = nullptr);
	~CoverColour() override;
	QString file() const { return file_; }
	QString picture() const { return picture_; }
	QVector3D tone() const { return tone_; }
	bool known() const { return known_now_; }
	void setFile(const QString& file);
	void setPicture(const QString& address);

signals:
	void fileChanged();
	void pictureChanged();
	void toneChanged();

private:
	void set(const QVector3D& tone);
	bool begin(const QString& name);           // whether its tone has to be found out
	void found(const QString& name, const QVector3D& tone);
	QString file_, picture_, wanted_;
	bool known_now_ = true;
	QVector3D tone_;
	QHash<QString, QVector3D> known_;
	QThreadPool pool_;
};
