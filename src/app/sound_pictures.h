// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Pictures of what is heard: the numbers the visuals page draws (VisualsPage.qml). They are made
// from the copy of the audio the player hands to its output (engine/tap.h), at the moment being
// heard, so they are right for every output: PipeWire, a card directly, a player on the network.
// Nothing is copied or worked out while nobody looks (look(false), the state it starts in).
//
// Values glide towards what is measured, peaks wait and fall. Whether a picture may flash with music that goes off and on is the
// listener's to say (`pace`). Coordinates of lines are 1000 by 500.
#include <QElapsedTimer>
#include <QList>
#include <QObject>
#include <QPointF>
#include <QSizeF>
#include <QTimer>
#include <QVariantList>

#include <array>
#include <complex>
#include <functional>
#include <memory>
#include <utility>
#include <vector>

#include "flash_limit.h"

namespace arietta {
class Tap;
}

class SoundPictures : public QObject {
	Q_OBJECT
	Q_PROPERTY(QVariantList leftLines READ leftLines NOTIFY changed)
	Q_PROPERTY(QVariantList rightLines READ rightLines NOTIFY changed)
	Q_PROPERTY(QSizeF screen MEMBER screen_)                  // the size the pictures are drawn at, in pixels
	// The bars and the oscilloscope as a graphics card draws them (TubeBars.qml, ScopeLines.qml) and not as they are without one: what
	// Calm goes by is the light of what is shown.
	Q_PROPERTY(bool card READ card WRITE setCard NOTIFY cardChanged)
	// Calm: no picture flashes more than WCAG 2.2 allows, and what would is held back (flash_limit.h). Else every one follows
	// the sound as it comes, however often that goes on and off: only where the listener has asked for it.
	Q_PROPERTY(QString pace MEMBER pace_ NOTIFY paceChanged)       // "fast": lively; "calm"; "": not said yet, and calm until it is
	// How high the pictures of the frequencies reach, in Hz: to half the rate of the file that plays, but no lower than that of
	// a CD and no higher than 40 kHz.
	Q_PROPERTY(double top READ top NOTIFY topChanged)
	Q_PROPERTY(QList<qreal> lights READ lights NOTIFY changed)     // bass, middle and treble for each side of the mark
	Q_PROPERTY(QList<QPointF> leftCurve READ leftCurve NOTIFY changed)
	Q_PROPERTY(QList<QPointF> rightCurve READ rightCurve NOTIFY changed)
	Q_PROPERTY(QList<qreal> bars READ bars NOTIFY changed)          // 0..1, 48 bars
	Q_PROPERTY(QList<qreal> barPeaks READ barPeaks NOTIFY changed)
	Q_PROPERTY(QList<qreal> meters READ meters NOTIFY changed)      // dBFS: peak L, peak R, RMS L, RMS R, highest L, highest R
	Q_PROPERTY(qreal lufs READ lufs NOTIFY changed)                 // how loud the last three seconds were (BS.1770), -120 for silence
	// The same a quarter of a second at a time, the last minute of the stretch being heard: NaN for what nobody looked at.
	Q_PROPERTY(QList<qreal> minute READ minute NOTIFY minuteChanged)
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
	QVariantList rightLines() const { line_asked_.asks(clock()); return lines_[1]; }
	QSizeF screen() const { return screen_; }
	bool card() const { return card_; }
	void setCard(bool card);
	double shape() const;                                     // how tall the screen is, for its width
	QList<qreal> lights() const { return lights_; }

	bool calm() const { return pace_ != QLatin1String("fast"); }
	double top() const { return top_; }
	// The rate of the file that is heard (of DSD its own). 0: not known, and it goes by what reaches the output.
	void setFileRate(double hz);

	// The two scopes ask for consecutive sample pairs only while visible.
	quint64 stretch() const { return stretch_; }
	double position() const { return at_; }
	// For a picture that reads the copy itself: it, and the clock it is read by.
	std::shared_ptr<arietta::Tap> tap() const { return tap_; }
	float level() const { return level_; }      // how loud it is lately; what the vectorscope is sized by
	double clock() const { return time_ ? time_() : clock_.isValid() ? (double)clock_.nsecsElapsed() / 1e9 : 0; }
	// For the tests: another clock than this computer's, in seconds, so that a film is the same however busy it is.
	void setClock(std::function<double()> time) { time_ = std::move(time); }
	QList<QPointF> vectors(double seconds) const;
	QList<QPointF> curve() const { return curve_; }
	QList<QPointF> leftCurve() const { return stereo_[0]; }
	QList<QPointF> rightCurve() const { return stereo_[1]; }
	QList<qreal> bars() const { bars_asked_.asks(clock()); return bars_; }
	QList<qreal> barPeaks() const { return bar_peaks_; }
	QList<qreal> meters() const { return meters_; }
	qreal lufs() const { return lufs_; }
	QList<qreal> minute() const { return minute_; }
	QList<qreal> vu() const { return {vu_[0], vu_[1]}; }
	QList<qreal> waveLeft() const { return wave_lr_[0]; }
	QList<qreal> waveRight() const { return wave_lr_[1]; }
	qreal loud() const { return loud_; }
	qreal beat() const { return beat_; }
	qreal tone() const { return tone_; }
	bool silent() const { return silent_; }
	// What moves at once: how the bass, the middle and the treble stand out this moment of what each has been in the
	// last second (0..1), from the samples in blocks of 4 ms and not from the spectrum, whose
	// window is 170 ms long and smears every hit.
	const std::array<float, 3>& quick() const { return quick_; }
	// For the stereo pictures (stereo_art.h): each band's power in each channel, linear and
	// unsmoothed (a full-scale tone is about 1).
	const std::vector<float>& power(int channel) const { return power_[channel]; }
	// The same from 20 Hz to top().
	const std::vector<float>& highPower(int channel) const { return high_power_[channel]; }
	// How wide each of those bands is in stereo, lately (some tenth of a second): 0 for one sound, wherever it stands between the
	// channels and however loud it is, 1 where they have nothing in common or are opposed.
	const auto& apart() const { return apart_; }
	// Each note from E1 (MIDI 28) to C8 (108): the amplitude of the strongest peak of the spectrum
	// that lies within half a semitone of it (a tone at full scale is about 1), 0 for none. Peaks
	// are placed between the bins by a parabola, so notes are told apart down to about 80 Hz; below
	// that two neighbouring notes may share a peak.
	static constexpr int kLowNote = 28, kNotes = 81;
	const std::vector<float>& notes() const { return notes_; }
	// How much of that peak is in each channel.
	const std::vector<float>& notes(int channel) const { return side_notes_[channel]; }
	// And how far it stands out of the sound about it, in dB (the middle one of the 24 bins beside it): some 30 for a string, below 12
	// for what a hiss or a cymbal happens to have there.
	const std::vector<float>& clear() const { return clear_; }

	static constexpr int kWidth = 1000, kHeight = 500;
	static constexpr int kBands = 120;
	static constexpr int kRate = 48000;   // what the copy is brought to here, whatever its own rate

	// For the tests: works out one frame as if `seconds` had passed, without the timer.
	void step(double seconds);

signals:
	void changed();
	void paceChanged();
	void cardChanged();
	void topChanged();
	void minuteChanged();
	// One column of the spectrogram, 20 Hz to `top` in each channel, timed by the samples that have actually played.
	// (`now`: by the clock.)
	void spectrumFrame(quint64 stretch, double seconds, const QList<qreal>& left, const QList<qreal>& right, double top, double now);

private:
	void tick();
	bool fetch();
	void scopeLine(const QVariantList (&before)[2]);
	void lightLine(int channel, const QList<QPointF>& line);
	void bassPulse(double previous, bool restart);
	void analyse(double seconds);
	void reach(double seconds);
	void bars(double seconds);
	void own(double seconds, bool anew);
	void levels();
	void loudness(double missed, bool anew);

	std::shared_ptr<arietta::Tap> tap_;
	QTimer timer_;
	QElapsedTimer clock_;
	std::function<double()> time_;
	double last_ = 0;
	int lookers_ = 0, compact_ = 0;
	quint64 stretch_ = 0;
	double at_ = 0;
	std::vector<float> left_, right_;   // last 300 ms, at kRate
	std::vector<float> input_l_, input_r_;
	// What is measured is measured on the samples as they are: brought to kRate between two of them, a tone of 10 kHz loses 1.5 dB.
	// `own_rate_`: of input_l_ and input_r_, of which own_end_ have been heard. The meters' last 300 ms, those of a file of PCM as
	// high as it goes; of DSD without the noise above 20 kHz. `fresh_` of them are new; own_at_ is where they end in the stretch.
	double own_rate_ = kRate, own_heard_ = 0, meter_rate_ = kRate;
	size_t own_end_ = 0, fresh_ = 0;
	int64_t own_at_ = 0;
	bool dsd_ = false;
	std::vector<float> meter_l_, meter_r_;
	std::vector<std::complex<float>> spectrum_;
	std::vector<float> channel_[2];
	std::vector<float> power_[2];
	// What goes up to `top_` is worked out from the copy as it is, at its own rate, not from what is brought to kRate.
	double top_ = 22050, file_rate_ = 0, wide_rate_ = 0, wide_heard_ = 0;
	std::vector<float> wide_l_, wide_r_, high_power_[2], high_;
	std::array<std::array<float, 3>, kBands> lately_{};     // (the power of left and right, and what they have in common)
	std::array<float, kBands> apart_{};
	QString pace_;
	std::vector<float> notes_ = std::vector<float>(kNotes, 0.f), side_notes_[2] = {notes_, notes_}, clear_ = notes_;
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
	// How loud the last three seconds were (ITU-R BS.1770, EBU Tech 3341's "short-term"): the weighted power of each
	// fiftieth of a second of them, every one counting as much as the others.
	struct Ear {
		static constexpr int kSteps = 150;
		double state[2][4] = {}, filling = 0;
		std::array<double, kSteps> steps{};
		int in_step = 0, made = 0, since_noted = 0;         // (since_noted: in quarters of a sample)
		double rate = 0;
		std::array<double, 10> k{};
	} ear_;
	double lufs_ = -120;
	QList<qreal> minute_;
	bool card_ = false;
	static constexpr int kLineAcross = 341, kBarsDown = 48, kLeastRows = 48, kMostRows = 171;
	// How many rows the gates of the line and of the bars have: each as tall as four of the meter's cells (3 pixels of 1024 across), however
	// tall the screen is. (With 48 on an upright one, twelve of them, what went over the limit now and then was not seen.)
	int rows_ = kLeastRows;
	void setRows();
	// What the bars would do if they only followed the sound, and what they do.
	FlashLimit bars_limit_{48, kBarsDown, 0.55f}, bars_shown_{48, kBarsDown, 0.55f};
	FlashGate bars_gate_{48, kLeastRows, FlashGate::Little, 0.55f}, line_gate_{kLineAcross, kLeastRows, FlashGate::Much};
	std::vector<float> bars_light_, line_grid_ = std::vector<float>(kLineAcross * kLeastRows);
	float bar_over_[48] = {};                  // how high they are held where that would flash
	// Whether the page took what was made last (of the lines, the right one), so shows it: what it does not is not worked out, but
	// however late a frame comes, none that is seen is left out. Nor is the first one, which is seen before any is asked about: the gate begins with it.
	struct Asked {
		bool now = false, first = false;
		double at = 0, last = -9;
		void asks(double when) { if (!now) now = true, at = when; }
		// Of the one that the next takes the place of: whether it is seen, and whether it is the first for a second or more.
		bool seen(bool calm) {
			const bool is = std::exchange(now, false) && calm;
			first = is && (at < last || at - last > 1);
			if (is) last = at;
			return is;
		}
	};
	mutable Asked line_asked_, bars_asked_;
	QSizeF screen_{1024, 576};
	double vu_[2] = {-20, -20}, vu_speed_[2] = {0, 0}, vu_power_[2] = {0, 0};
	struct Bass {
		struct Filter {
			double dc = 0, low[4] = {};
			double sample(double value);
		} channel[2];
		double peak = 0, raw = 0, previous[12] = {};
		int samples = 0, age = 0;
	} bass_;
	struct Lively {
		float env = 0, mean = -200, spread = 0, now = 0, to = 0;
		void block(float peak);
	} lively_[3];
	struct Split { float low = 0, high[2] = {}; } split_[2];
	std::array<float, 3> quick_{};
	float side_peak_[3][2] = {};                  // of each side: this block's
	float level_ = 0.2f, loud_ = 0, beat_ = 0;
	float tone_ = 0.4f, centre_ = 0, centre_mean_ = 0.45f;
	bool silent_ = true;
};
