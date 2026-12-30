// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/ripper.h"

#include <QDir>
#include <QStandardPaths>
#include <QUrl>

#include <chrono>
#include <thread>

#include "app/discs.h"
#include "app/playback.h"
#include "engine/encoder.h"
#include "engine/rip_drive.h"
#include "library/rip_drives.h"
#include "library/rip_job.h"

using namespace arietta;

namespace {

// The rip's headline: "No errors" only where every track was proved accurate. A track read once, or
// twice alike, with no database to compare it with is not wrong as far as anything here can see,
// but a sector the drive gives wrongly without saying so goes unseen: the headline said "No
// errors." for such rips too, also where no track at all was proved.
QString rip_summary(int tracks, int accurate, int doubtful) {
	if (doubtful > 0)
		return Ripper::tr("%n track(s) may not be right: a sector was never read the same way often enough, or the databases know the track otherwise.", "", doubtful);
	if (accurate >= tracks) return Ripper::tr("No errors: every track proved accurate.");
	if (accurate == 0)
		return Ripper::tr("No sector was left in doubt, but none of the %n track(s) could be proved accurate by the databases: a sector the drive gives wrongly without saying so is not seen.", "", tracks);
	return Ripper::tr("No sector was left in doubt; %1 of %n track(s) proved accurate by the databases, the others could not be: a sector the drive gives wrongly without saying so is not seen in those.", "", tracks).arg(accurate);
}

QString text(const std::string& s) { return QString::fromStdString(s); }

}  // namespace

QString pregap_warning(int unread) {
	if (unread <= 0) return {};
	return Ripper::tr("%n sector(s) before track 1 could not be read. If music is hidden there, it is missing from this rip.", "", unread);
}

namespace {

const char* stage_name(RipStage s) {
	switch (s) {
		case RipStage::Table: return "table";
		case RipStage::AccurateRip: return "accuraterip";
		case RipStage::Ctdb: return "ctdb";
		case RipStage::Offset: return "offset";
		case RipStage::Codes: return "codes";
		case RipStage::Reading: return "reading";
		case RipStage::Checking: return "checking";
		case RipStage::ReadingAgain: return "again";
		case RipStage::Settling: return "settling";
		case RipStage::Repairing: return "repairing";
	}
	return "";
}

const char* verdict_name(RipVerdict v) {
	switch (v) {
		case RipVerdict::Accurate: return "accurate";
		case RipVerdict::Agreed: return "agreed";
		case RipVerdict::Doubtful: return "doubtful";
		case RipVerdict::Stopped: return "stopped";
		case RipVerdict::Repaired: return "repaired";
		case RipVerdict::Mended: return "unproven";
		case RipVerdict::ReadOnce: return "once";
	}
	return "";
}

}  // namespace

Ripper::Ripper(Discs* discs, Playback* playback, const QString& memory, bool ask, QObject* parent)
    : QObject(parent), discs_(discs), playback_(playback), memory_(memory), ask_(ask) {}

Ripper::~Ripper() {
	if (!job_) return;
	std::unique_lock lock(job_->mutex);
	job_->owner = nullptr;
	job_->stop = true;
	// A rip stops at its next piece; a drive may take seconds over one. Not waited for longer:
	// what it was writing is left as a hidden working copy, which the next rip of the disc replaces.
	job_->ended.wait_for(lock, std::chrono::seconds(5), [&] { return job_->done; });
}

QString Ripper::usualFolder() const {
	const QString music = QStandardPaths::writableLocation(QStandardPaths::MusicLocation);
	return QUrl::fromLocalFile(music.isEmpty() ? QDir::homePath() : music).toString();
}

void Ripper::setAddresses(const QString& accuraterip, const QString& ctdb) {
	ar_base_ = accuraterip;
	ctdb_base_ = ctdb;
}

bool Ripper::waitDone(int ms) {
	if (!job_) return true;
	std::shared_ptr<Job> job = job_;
	std::unique_lock lock(job->mutex);
	return job->ended.wait_for(lock, std::chrono::milliseconds(ms), [&] { return job->done; });
}

void Ripper::put(const QVariantMap& changes) {
	for (auto it = changes.begin(); it != changes.end(); ++it) state_[it.key()] = it.value();
	emit changed();
}

void Ripper::ended() {
	discs_->setRipping(false);
	const QString st = state_.value("state").toString();
	if (st == QStringLiteral("done")) {
		const int n = state_.value("results").toList().size(), accurate = state_.value("accurate").toInt(), doubtful = state_.value("doubtful").toInt();
		const QString pregap = state_.value("pregap").toString();
		playback_->noteForListener((doubtful > 0 ? Ripper::tr("The CD is ripped; %n track(s) may not be right (the log says where).", "", doubtful)
		                                         : Ripper::tr("The CD is ripped: %1 of %n track(s) proved accurate.", "", n).arg(accurate)) +
		                           (pregap.isEmpty() ? QString() : QStringLiteral(" ") + pregap));
	} else if (st == QStringLiteral("failed")) playback_->noteForListener(Ripper::tr("The CD could not be ripped: %1").arg(state_.value("problem").toString()));
}

void Ripper::stop() {
	if (!job_) return;
	std::lock_guard lock(job_->mutex);
	job_->stop = true;
}

void Ripper::readOnce(bool once) {
	if (state_.value("state").toString() != QStringLiteral("working") || !job_) return;
	{
		std::lock_guard lock(job_->mutex);
		job_->once = once;
	}
	put({{"once", once}});
}

void Ripper::start(const QVariantMap& options) {
	if (state_.value("state").toString() == QStringLiteral("working")) return;
	if (!discs_->present()) {
		state_ = {{"state", "failed"}, {"problem", Ripper::tr("There is no CD in the drive.")}};
		emit changed();
		return;
	}
	const QString given = options.value("folder").toString();
	const QString folder = given.startsWith(QStringLiteral("file:")) ? QUrl(given).toLocalFile() : given;
	if (folder.isEmpty()) {
		state_ = {{"state", "failed"}, {"problem", Ripper::tr("No folder is chosen.")}};
		emit changed();
		return;
	}
	RipOptions o;
	o.folder = QDir(folder).absolutePath().toStdString();
	if (const EncodeKind* kind = encode_kind(options.value("kind", QStringLiteral("flac")).toString().toStdString())) o.as = kind->as;
	o.kbps = (unsigned)std::clamp(options.value("kbps").toInt(), 0, 1000);
	o.one_file = options.value("oneFile").toBool();
	o.always_test = options.value("testAll").toBool();
	o.hidden_track = options.value("hiddenTrack", true).toBool();
	if (ask_ && options.value("check", true).toBool()) {
		RipFetch plain = plain_fetch();
		const std::string ar = ar_base_.toStdString(), ctdb = ctdb_base_.toStdString();
		o.fetch = [plain, ar, ctdb](const std::string& url, std::string& body, std::string& why) {
			std::string to = url;
			const std::string ar_at = "http://www.accuraterip.com/accuraterip/", ctdb_at = "http://db.cuetools.net/";
			if (!ar.empty() && to.rfind(ar_at, 0) == 0) to = ar + to.substr(ar_at.size());
			if (!ctdb.empty() && to.rfind(ctdb_at, 0) == 0) to = ctdb + to.substr(ctdb_at.size());
			return plain(to, body, why);
		};
	}
	const RipNames names = discs_->ripNames();
	const std::string device = discs_->disc().device;
	const std::string memory = memory_.toStdString();

	discs_->stopWhatPlaysFromIt();
	discs_->setRipping(true);
	const bool once = options.value("once").toBool();
	state_ = {{"state", "working"}, {"stage", "table"}, {"track", 0}, {"tracks", (int)discs_->disc().tracks.size()}, {"part", 0.0},
	          {"pace", 0.0}, {"left", -1.0}, {"once", once}, {"disc", discs_->discId()}};
	emit changed();

	auto job = std::make_shared<Job>();
	job->owner = this;
	job->once = once;
	job_ = job;
	o.read_once = [job] {
		std::lock_guard lock(job->mutex);
		return job->once;
	};
	std::thread([job, o, names, device, memory]() {
		// What the window is to know, posted to it while it is there.
		auto post = [&](QVariantMap changes, bool last = false) {
			std::lock_guard lock(job->mutex);
			if (Ripper* owner = job->owner)
				QMetaObject::invokeMethod(owner, [owner, changes, last] {
					owner->put(changes);
					if (last) owner->ended();
				}, Qt::QueuedConnection);
		};
		auto stopped = [&] {
			std::lock_guard lock(job->mutex);
			return job->stop;
		};
		// The player may still be letting go of the drive (its reader reads ahead on a thread).
		std::this_thread::sleep_for(std::chrono::milliseconds(300));
		std::string why;
		std::unique_ptr<RipDrive> drive = open_rip_drive(device, &why);
		QVariantMap end;
		if (!drive) {
			end = {{"state", "failed"}, {"problem", text(why)}};
		} else {
			std::string how;
			const DriveTraits traits = prepare_drive(*drive, memory, o.fetch, &how, [&] { post({{"stage", "drive"}, {"part", 0.0}}); }, stopped);
			RipStage stage = RipStage::Table;
			int track = -1;
			double part = -1, said_at = -100;
			const RipReport r = rip_disc(*drive, traits, names, o, [&](const RipProgress& p) {
				// The time left changes with every piece read: said every few seconds at most.
				const double now = drive->clock();
				if (p.stage != stage || p.track != track || p.part - part >= 0.002 || now - said_at >= 5) {
					stage = p.stage;
					track = p.track;
					part = p.part;
					said_at = now;
					post({{"stage", stage_name(p.stage)}, {"track", p.track}, {"tracks", p.tracks}, {"part", p.part}, {"pace", p.pace}, {"left", p.seconds_left}});
				}
				return !stopped();
			});
			remember_drive(memory, drive->identity(), r.traits);
			QVariantList results;
			int accurate = 0, doubtful = 0;
			for (const RipTrack& t : r.tracks) {
				bool mended = t.tested && t.test_crc != t.copy_crc;
				for (const Suspect& s : t.suspects) mended = mended || s.reads > 1;
				results.push_back(QVariantMap{{"number", t.number},
				                              {"title", text(t.title)},
				                              {"verdict", verdict_name(t.verdict)},
				                              {"ar", t.ar_match.accurate() ? t.ar_match.confidence : 0},
				                              {"ctdb", t.ctdb_confidence},
				                              {"mended", mended},
				                              {"repaired", (qint64)t.repaired}});
				accurate += t.verdict == RipVerdict::Accurate || t.verdict == RipVerdict::Repaired;
				doubtful += t.verdict == RipVerdict::Doubtful || t.verdict == RipVerdict::Mended;
			}
			const bool was_stopped = r.problem == "stopped";
			const bool answered = r.ctdb.asked || r.ar_said.find("in the database") != std::string::npos;
			end = {{"state", r.ok ? "done" : was_stopped ? "stopped" : "failed"},
			       {"problem", was_stopped ? QString() : text(r.problem)},
			       {"folder", text(r.folder)},
			       {"folderMeant", text(r.folder_meant)},
			       {"folderUrl", QUrl::fromLocalFile(text(r.folder)).toString()},
			       {"log", text(r.log)},
			       {"drive", text(drive->identity().name())},
			       {"offset", r.traits.offset},
			       {"results", results},
			       {"accurate", accurate},
			       {"databases", !o.fetch ? "off" : answered ? "asked" : "unreached"},
			       {"doubtful", doubtful},
			       {"summary", rip_summary((int)results.size(), accurate, doubtful)},
			       {"pregap", pregap_warning(r.pregap_unread)},
			       {"discInCtdb", r.ctdb.matched >= 0 ? r.ctdb.confidence : 0},
			       {"repaired", r.repair.done},
			       {"repairTried", r.repair.tried}};
		}
		drive.reset();
		post(end, true);
		std::lock_guard lock(job->mutex);
		job->done = true;
		job->ended.notify_all();
	}).detach();
}
