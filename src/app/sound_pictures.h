// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Pictures of what is heard: the numbers the visuals page draws (VisualsPage.qml). They are made
// from the copy of the audio the player hands to its output (engine/tap.h), at the moment being
// heard, so they are right for every output: PipeWire, a card directly, a player on the network.
// Nothing is copied or worked out while nobody looks (look(false), the state it starts in).
//
// Each picture moves calmly on purpose: values glide towards what is measured, peaks wait and
// fall, nothing jumps from one frame to the next. Coordinates of lines are 1000 by 500.
#include <QElapsedTimer>
#include <QList>
#include <QObject>
#include <QPointF>
#include <QTimer>
#include <QVariantList>

#include <complex>
#include <memory>
#include <vector>

namespace arietta {
class Tap;
}

class SoundPictures : public QObject {
	Q_OBJECT
	Q_PROPERTY(QVariantList leftLines READ leftLines NOTIFY changed)
	Q_PROPERTY(QVariantList rightLines READ rightLines NOTIFY changed)
	Q_PROPERTY(QList<qreal> lights READ lights NOTIFY changed)     // bass, middle and treble for each side of the mark
	Q_PROPERTY(QList<QPointF> leftCurve READ leftCurve NOTIFY changed)
	Q_PROPERTY(QList<QPointF> rightCurve READ rightCurve NOTIFY changed)
	Q_PROPERTY(QList<qreal> bars READ bars NOTIFY changed)          // 0..1, 48 bars
	Q_PROPERTY(QList<qreal> barPeaks READ barPeaks NOTIFY changed)
	Q_PROPERTY(QList<qreal> meters READ meters NOTIFY changed)      // dBFS: peak L, peak R, RMS L, RMS R, highest L, highest R
	Q_PROPERTY(QList<qreal> vu READ vu NOTIFY changed)              // the two needles, in VU (0 VU = -6 dBFS)
	Q_PROPERTY(QList<qreal> waveLeft READ waveLeft NOTIFY changed)  // -1..1 at 120 places, steady as the oscilloscope
	Q_PROPERTY(QList<qreal> waveRight READ waveRight NOTIFY changed)
	Q_PROPERTY(qreal loud READ loud NOTIFY changed)                 // 0..1, slow
	Q_PROPERTY(qreal beat READ beat NOTIFY changed)                 // 1 at a beat, dying away in a third of a second
	Q_PROPERTY(qreal tone READ tone NOTIFY changed)                 // 0 dark (bass) to 1 bright (treble), slow
	Q_PROPERTY(bool silent READ silent NOTIFY changed)              // nothing is heard (stopped, or nothing in the copy)
public:
	explicit SoundPictures(std::shared_ptr<arietta::Tap> tap, QObject* parent = nullptr);
	~SoundPictures() override;

	// A page shows the pictures (true) or no longer does.
	Q_INVOKABLE void look(bool looking, bool compact = false);

	QVariantList leftLines() const { return lines_[0]; }
	QVariantList rightLines() const { return lines_[1]; }
	QList<qreal> lights() const { return lights_; }

	// The two scopes ask for consecutive sample pairs only while visible.
	quint64 stretch() const { return stretch_; }
	double position() const { return at_; }
	QList<QPointF> vectors(double seconds) const;
	QList<QPointF> curve() const { return curve_; }
	QList<QPointF> leftCurve() const { return stereo_[0]; }
	QList<QPointF> rightCurve() const { return stereo_[1]; }
	QList<qreal> bars() const { return bars_; }
	QList<qreal> barPeaks() const { return bar_peaks_; }
	QList<qreal> meters() const { return meters_; }
	QList<qreal> vu() const { return {vu_[0], vu_[1]}; }
	QList<qreal> waveLeft() const { return wave_lr_[0]; }
	QList<qreal> waveRight() const { return wave_lr_[1]; }
	qreal loud() const { return loud_; }
	qreal beat() const { return beat_; }
	qreal tone() const { return tone_; }
	bool silent() const { return silent_; }
	// For the stereo pictures (stereo_art.h): each band's power in each channel, linear and
	// unsmoothed (a full-scale tone is about 1).
	const std::vector<float>& power(int channel) const { return power_[channel]; }
	// Each note from E1 (MIDI 28) to C8 (108): the amplitude of the strongest peak of the spectrum
	// that lies within half a semitone of it (a tone at full scale is about 1), 0 for none. Peaks
	// are placed between the bins by a parabola, so notes are told apart down to about 80 Hz; below
	// that two neighbouring notes may share a peak.
	static constexpr int kLowNote = 28, kNotes = 81;
	const std::vector<float>& notes() const { return notes_; }

	static constexpr int kWidth = 1000, kHeight = 500;
	static constexpr int kBands = 120;
	static constexpr int kRate = 48000;   // what the copy is brought to here, whatever its own rate

	// For the tests: works out one frame as if `seconds` had passed, without the timer.
	void step(double seconds);

signals:
	void changed();
	// One column of the spectrogram, timed by the samples that have actually played.
	void spectrumFrame(quint64 stretch, double seconds, const QList<qreal>& bands);

private:
	void tick();
	bool fetch();
	void scopeLine();
	void bassPulse(double previous, bool restart);
	void analyse(double seconds);
	void levels(size_t fresh);

	std::shared_ptr<arietta::Tap> tap_;
	QTimer timer_;
	QElapsedTimer clock_;
	double last_ = 0;
	int lookers_ = 0, compact_ = 0;
	quint64 stretch_ = 0;
	double at_ = 0;
	std::vector<float> left_, right_;   // last 300 ms, at kRate
	std::vector<float> input_l_, input_r_;
	std::vector<std::complex<float>> spectrum_;
	std::vector<float> channel_[2];
	std::vector<float> power_[2];
	std::vector<float> notes_ = std::vector<float>(kNotes, 0.f);
	QList<QPointF> stereo_[2];
	std::vector<float> shown_[2];
	std::vector<float> smooth_;
	std::vector<float> wave_lr_shown_[2];
	QVariantList lines_[2];
	QList<qreal> lights_ = {0, 0, 0, 0, 0, 0};
	QList<QPointF> curve_;
	QList<qreal> bars_, bar_peaks_, meters_, wave_lr_[2];
	float hold_[2] = {-120, -120}, hold_age_[2] = {0, 0}, shown_peak_[2] = {-120, -120};
	float bar_hold_[48] = {}, bar_age_[48] = {};
	double vu_[2] = {-20, -20}, vu_speed_[2] = {0, 0}, vu_power_[2] = {0, 0};
	struct Bass {
		struct Filter {
			double dc = 0, low[4] = {};
			double sample(double value);
		} channel[2];
		double peak = 0, raw = 0, previous[12] = {};
		int samples = 0, age = 0;
	} bass_;
	float level_ = 0.2f, loud_ = 0, beat_ = 0;
	float tone_ = 0.4f, centre_ = 0, centre_mean_ = 0.45f;
	bool silent_ = true;
};
