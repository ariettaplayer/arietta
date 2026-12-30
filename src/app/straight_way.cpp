// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// "Play straight to it": offered beside the words that say why the device does not get what is in the file,
// where the one reason is the way there (the sound system's rate, its volume, its mixer), and the same device
// taken directly would get this very file as it is.
#include "app/playback.h"

#include <QTimer>

#include <algorithm>

#include "engine/system_audio.h"

using namespace arietta;

namespace {
// The state of a stream's first moments ("not checked yet") is no reason to offer anything.
constexpr qint64 kStands = 1500;
}  // namespace

void Playback::setDirectWay(std::function<DeviceCaps(const std::string&)> way, double system_gain) {
	direct_way_ = std::move(way);
	straight_gain_ = system_gain;
}

void Playback::lookForStraightWay() {
	const NowPlaying& now = state_.now;
	const bool shared = output_.kind == QLatin1String("default") || output_.kind == QString::fromStdString(route_kind(Route::Shared)) ||
	                    (direct_way_ && output_.kind == QLatin1String("none"));        // (a test's window, which plays into nothing)
	// What Arietta does only because the way asks for it; anything else was switched on by the listener, and would
	// be at work on the other way too. (Its own volume as well.)
	const bool nothing_wanted = state_.volume_db >= 0.0 && state_.to_dsd == 0 && !state_.upsampling &&
	                            std::all_of(now.stage_kinds.begin(), now.stage_kinds.end(), [](const std::string& k) { return k == "resample" || k == "dither" || k == "dsd-to-pcm" || k == "arrange"; });
	if (!state_.playing || !shared || now.exact || !nothing_wanted || now.source_format.kind == SampleKind::Coded || checking_) {
		straight_since_.invalidate();
		offerStraightWay({});
		return;
	}
	if (!straight_since_.isValid()) {
		straight_since_.start();
		QTimer::singleShot(kStands + 50, this, [this] { if (session_ && !closing_) lookForStraightWay(); });      // (nothing else may happen until then: a pause)
	}
	if (straight_since_.elapsed() < kStands) return;
	// Asked once for each device the music goes to ("the default" may be another by now), away from the window's thread.
	const QString key = outputKey(output_) + QLatin1Char('|') + QString::fromStdString(now.device);
	if (key != straight_key_) {
		straight_key_ = key;
		straight_device_ = {};
		offerStraightWay({});
		straight_pool_.setMaxThreadCount(1);
		straight_pool_.start([this, key, way = direct_way_, id = output_.id.toStdString(), plays_on = now.device] {
			// "The default" may lead this stream elsewhere (moved in the system's mixer): the way is that of the device it plays on.
			std::string from = id;
			if (!way && (id.empty() || id == "default")) {
				const std::vector<DeviceCaps> all = list_outputs(Route::Shared);
				const auto named = [&](const DeviceCaps& d) { return d.name == plays_on; };
				const auto one = std::find_if(all.begin(), all.end(), named);
				const bool is_default = std::any_of(all.begin(), all.end(), [&](const DeviceCaps& d) { return named(d) && d.is_default; });
				if (!is_default && std::count_if(all.begin(), all.end(), named) == 1) from = one->id;
			}
			DeviceCaps device = way ? way(from) : direct_way(from);
			QMetaObject::invokeMethod(this, [this, key, device = std::move(device)] {
				if (closing_ || key != straight_key_) return;
				straight_device_ = device;
				lookForStraightWay();
			}, Qt::QueuedConnection);
		});
		return;
	}
	// What was switched on for that way when it was last used would be at work on it again.
	const QJsonObject kept = per_output_.value(QString::fromStdString(route_kind(Route::Direct)) + QLatin1Char(':') + QString::fromStdString(straight_device_.id)).toObject();
	const bool changed_there = kept.value("mono").toBool() || kept.value("upsampling").toBool() || kept.value("toDsd").toInt() != 0 || kept.value("crossfeed").toInt() != 0 ||
	                           !kept.value("equaliser").toString().isEmpty() || !kept.value("correction").toString().isEmpty();
	if (straight_device_.id.empty() || changed_there || !takes_as_it_is(straight_device_, now.source_format)) {
		offerStraightWay({});
		return;
	}
	offerStraightWay({{"name", QString::fromStdString(straight_device_.name)}, {"louder", (straight_gain_ >= 0 ? straight_gain_ : now.system_gain) < 0.99}});
}

void Playback::offerStraightWay(const QVariantMap& offer) {
	if (offer == straight_) return;
	straight_ = offer;
	emit straightChanged();
}

void Playback::goStraight() {
	if (straight_.isEmpty() || !session_ || busyChecking()) return;
	const QString name = straight_.value("name").toString();
	// What the sound system took from the level is gone on the other way: it does not come as a surprise.
	// (As things stand and not as they are shown: another song may have been asked for in the pause, and is being opened.)
	const SessionState stands = session_->state();
	const bool louder = straight_.value("louder").toBool() && stands.goes_on && !stands.place_paused;
	const QString id = QString::fromStdString(straight_device_.id);
	offerStraightWay({});
	if (louder) session_->set_paused(true);
	chooseOutput(QString::fromStdString(route_kind(Route::Direct)), id);
	note(louder ? tr("Paused, because it will be louder now: your system had turned %1 down, and nothing does that on the straight way. Turn down your amplifier or headphones, then press play.").arg(name)
	            : tr("Playing straight to %1. Other programs cannot use it meanwhile. To go back, choose another output beside the volume.").arg(name));
}
