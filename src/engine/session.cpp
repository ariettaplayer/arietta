// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine/session.h"

#include <algorithm>
#include <atomic>
#include <unordered_map>
#include <unordered_set>

namespace arietta {

namespace {

// The place in a track is reported four times a second. A step longer than this between two
// reports is a jump the listener made, not listening.
constexpr double kLongestStep = 2.0;

}  // namespace

Session::Session(std::unique_ptr<Output> output, SessionEvents events) : events_(std::move(events)), player_(std::move(output)) {
	queue_changed();
	PlayerEvents on;
	on.on_track = [this](const NowPlaying& np) {
		if (np.retitled) {
			// The same entry under other names (a station's next song): it goes on as it was.
			{
				std::lock_guard lock(mutex_);
				if (np.id != current_id_ || !playing_) return;
				now_.info = np.info;
			}
			if (events_.on_track) events_.on_track();
			return;
		}
		{
			std::lock_guard lock(mutex_);
			if (np.id != current_id_ || !playing_) position_ = std::max(0.0, np.from);   // the place is said with it
			// Another entry: heard from where it begins (further in, as when the queue of last time is
			// taken up again: what lies before that was not heard now). The same
			// entry in a new stream: on from wherever the next report says it is.
			const bool another = np.id != current_id_ || !playing_;
			if (another) {
				heard_ = 0;
				// The entry the session before was at goes on here; anything else, or that entry from
				// another place, is a hearing of its own.
				before_ = np.id == carried_.entry && np.from >= carried_from_ - 0.5 ? carried_ : Hearing{};
				carried_ = {};
			}
			heard_until_ = another ? std::max(0.0, np.from) : -1;
			current_id_ = np.id;
			playing_ = true;
			now_ = np;
			duration_ = np.duration;
			// Kept, because the entry may be gone from the queue by the time it is left.
			const size_t at = place_of(np.id);
			current_library_track_ = at < entries_.size() ? entries_[at].item.library_track : 0;
			current_item_ = at < entries_.size() ? entries_[at].item : QueueItem{};
		}
		if (events_.on_track) events_.on_track();
	};
	on.names_of = [this](uint64_t entry) {
		TrackInfo names;
		std::lock_guard lock(mutex_);
		for (const Entry& e : entries_) {
			if (e.item.id != entry) continue;
			names.title = e.item.title;
			names.artist = e.item.artist;
			names.album = e.item.album;
			break;
		}
		return names;
	};
	on.on_left = [this](const NowPlaying& np, double position, bool ended) {
		int64_t track = 0;
		Listened listened;
		bool known = false;
		Hearing before;
		{
			std::lock_guard lock(mutex_);
			if (np.id == current_id_) {
				known = true;
				track = current_library_track_;
				listened.title = current_item_.title;
				listened.artist = current_item_.artist;
				listened.album = current_item_.album;
				if (heard_until_ >= 0 && position > heard_until_ && position - heard_until_ < kLongestStep) heard_ += position - heard_until_;
				listened.seconds = heard_;
				before = before_;
				before_ = {};
				heard_ = 0;
				heard_until_ = -1;
			}
		}
		// Heard: to its end, or for half its length, or for four minutes (the time it played, not the
		// place it was left at: a jump to near the end is no play). Left before that for something else: a
		// skip. (Left for silence, as by "stop", by an output that failed or when the program is closed: neither.)
		const double in_all = known ? before.seconds + listened.seconds : ended ? position : 0.0;
		const bool enough = ended || (np.duration > 0 && in_all >= std::min(np.duration / 2, 240.0));
		const bool heard = enough && !before.counted;       // (once, though the output was changed meanwhile)
		if (known) {
			std::lock_guard lock(mutex_);
			last_ = {ended ? 0 : np.id, in_all, enough || before.counted};
			// Stopped in the middle of it (an output that failed): "play" goes on with the same hearing.
			if (!ended && !player_.standing().going) carried_ = last_, carried_from_ = position;
		}
		// Said also of an entry left before anything of it was reported, if it was begun at a place:
		// where it was left is worth keeping though it is no play.
		if (known && events_.on_listened && (listened.seconds > 0 || heard || position > 0)) {
			listened.library_track = track;
			listened.path = np.ref.path;
			listened.duration = np.duration;
			listened.counted = heard;
			listened.left_at = std::max(0.0, position);
			listened.ended = ended;
			listened.codec = np.codec;
			listened.dsd = np.source_format.kind == SampleKind::DSD || np.converted_from_dsd;
			listened.whole_numbers = listened.dsd || np.source_format.pcm != PcmFormat::F32;
			events_.on_listened(listened);
		}
		if (track == 0 || !events_.on_heard) return;
		if (heard) events_.on_heard(track, true);
		else if (!before.counted && !player_.ends() && player_.standing().going) events_.on_heard(track, false);
	};
	on.on_progress = [this](double position, double duration, bool paused) {
		{
			std::lock_guard lock(mutex_);
			// What was heard since the last report: the way the place has moved on, unless it
			// moved by more than playing moves it between two reports (a jump), or back.
			if (!paused && heard_until_ >= 0 && position > heard_until_ && position - heard_until_ < kLongestStep) heard_ += position - heard_until_;
			heard_until_ = position;
			position_ = position;
			duration_ = duration;
			paused_ = paused;
		}
		if (events_.on_progress) events_.on_progress();
	};
	on.on_error = [this](const std::string& what) {
		if (events_.on_error) events_.on_error(what);
	};
	on.on_notice = [this](const std::string& what) {
		if (events_.on_notice) events_.on_notice(what);
	};
	on.on_interruption = [this](const Interruption& what) {
		if (events_.on_interruption) events_.on_interruption(what);
	};
	on.on_output_path = [this](const std::string& path) {
		std::lock_guard lock(mutex_);
		now_.output_path = path;
	};
	on.on_path_parts = [this](const NowPlaying& np) {
		{
			std::lock_guard lock(mutex_);
			now_.stages = np.stages;
			now_.stages_said = np.stages_said;
			now_.stage_kinds = np.stage_kinds;
			now_.way = np.way;
			now_.stream_rate = np.stream_rate;
			now_.system_rate = np.system_rate;
			now_.system_resampled = np.system_resampled;
			now_.device_path = np.device_path;
			now_.sent = np.sent;
			now_.device = np.device;
			now_.system_gain = np.system_gain;
			now_.exact = np.exact;
			now_.changes = np.changes;
			now_.checked = np.checked;
			now_.shaped = np.shaped;
			now_.own_gain = np.own_gain;
			now_.not_levelled = np.not_levelled;
			now_.not_levelled_said = np.not_levelled_said;
		}
		if (events_.on_progress) events_.on_progress();
	};
	on.on_volume = [this](double) {
		if (events_.on_progress) events_.on_progress();
	};
	on.on_idle = [this] {
		{
			std::lock_guard lock(mutex_);
			playing_ = paused_ = false;
			current_id_ = 0;
			position_ = duration_ = 0;
			now_ = NowPlaying{};
		}
		if (events_.on_track) events_.on_track();
	};
	player_.set_events(std::move(on));
	player_.set_stay(true);
	thread_ = std::thread([this] { player_.run(std::vector<QueueEntry>{}, SIZE_MAX); });
}

Session::~Session() { close(); }

Hearing Session::close() {
	{
		std::lock_guard lock(mutex_);
		last_ = {};
	}
	player_.stop();
	if (thread_.joinable()) thread_.join();
	std::lock_guard lock(mutex_);
	return last_.entry != 0 ? last_ : carried_;
}

size_t Session::place_of(uint64_t id) const {
	for (size_t i = 0; i < entries_.size(); ++i)
		if (entries_[i].item.id == id) return i;
	return entries_.size();
}

size_t Session::place_to_go_by() const { return place_of(player_.standing().entry); }

void Session::queue_changed() {
	static std::atomic<uint64_t> next{1};
	queue_version_ = next++;
}

SessionState Session::state(uint64_t have_queue) const {
	std::lock_guard lock(mutex_);
	SessionState s;
	s.queue_version = queue_version_;
	s.queue_kept = have_queue != 0 && have_queue == queue_version_;
	if (!s.queue_kept) {
		s.queue.reserve(entries_.size());
		for (const Entry& e : entries_) s.queue.push_back(e.item);
	}
	const size_t at = place_of(current_id_);
	s.current = playing_ && at < entries_.size() ? (int)at : -1;
	s.current_id = playing_ ? current_id_ : 0;
	s.playing = playing_;
	s.paused = paused_;
	s.position = position_;
	s.duration = duration_;
	s.now = now_;
	s.repeat = player_.repeat();
	s.shuffle = shuffle_ != Shuffle::Off;
	s.shuffle_mode = shuffle_;
	s.level = level_;
	s.level_target = level_target_;
	s.deemphasis = deemphasis_;
	s.crossfade = crossfade_;
	if (equaliser_) s.equaliser = equaliser_->name.empty() ? "unnamed" : equaliser_->name;
	if (correction_) s.correction = correction_->name.empty() ? "unnamed" : correction_->name;
	s.crossfeed = crossfeed_;
	s.speed = speed_;
	s.talk_speed = talk_speed_;
	s.to_dsd = to_dsd_;
	s.to_dsd_order = to_dsd_order_;
	s.upsampling = upsampling_;
	s.upsample_to = upsample_to_;
	s.streams = streams_;
	s.filter = filter_;
	// Where all that was asked leads, also while the player is still at it.
	const Standing stands = player_.standing();
	s.goes_on = stands.going;
	s.place_paused = stands.going && stands.paused;
	s.volume_db = stands.volume_db;
	s.place_is_last = stands.stop_after;
	s.stop_after = stands.stop_after || stands.held_back;       // (it stopped for that, and going on can still be asked for by taking it back)
	if (!entries_.empty()) {
		const size_t from = place_of(stands.entry);
		s.place = from < entries_.size() ? (int)from : 0;
		s.place_seconds = from < entries_.size() ? stands.seconds : 0;
	}
	if (!playing_) {
		s.resume = s.place;
		s.resume_seconds = s.place_seconds;
	}
	return s;
}

void Session::push_queue(size_t if_gone) {
	queue_changed();
	// Not shuffled, the queue as it stands is its natural order, also where the listener has made that
	// by hand: shuffling switched on and off again comes back to it.
	if (shuffle_ == Shuffle::Off)
		for (Entry& e : entries_) e.natural = next_natural_++;
	player_.set_queue(for_player(), if_gone);
}

std::vector<QueueEntry> Session::for_player() const {
	std::vector<QueueEntry> queue;
	queue.reserve(entries_.size());
	for (const Entry& e : entries_) queue.push_back({e.item.ref, e.item.id, e.item.loudness});
	return queue;
}

void Session::shuffle_behind(size_t index) {
	if (index + 1 >= entries_.size()) return;
	if (shuffle_ != Shuffle::Albums) {
		std::shuffle(entries_.begin() + (long)index + 1, entries_.end(), random_);
		return;
	}
	// By albums. What an entry belongs with: its album as the queue's maker named it, else its folder.
	const auto group_of = [](const Entry& e) {
		if (!e.item.group.empty()) return e.item.group;
		const size_t slash = e.item.ref.path.rfind('/');
		return slash == std::string::npos ? std::string() : "folder " + e.item.ref.path.substr(0, slash);
	};
	const std::string here = group_of(entries_[index]);
	const uint64_t now = entries_[index].natural;
	std::vector<Entry> rest_of_album, before_in_album;       // of the album being heard: what follows the entry, and what came before it
	std::vector<std::pair<std::string, std::vector<Entry>>> albums;
	std::unordered_map<std::string, size_t> where;           // of each album in `albums` (a queue may be a whole library: ten thousand of them)
	for (size_t i = index + 1; i < entries_.size(); ++i) {
		Entry& e = entries_[i];
		std::string group = group_of(e);
		if (group == here) {
			(e.natural > now ? rest_of_album : before_in_album).push_back(std::move(e));
			continue;
		}
		const auto found = where.try_emplace(group, albums.size());
		if (found.second) albums.emplace_back(std::move(group), std::vector<Entry>{});
		albums[found.first->second].second.push_back(std::move(e));
	}
	const auto in_order = [](std::vector<Entry>& list) { std::stable_sort(list.begin(), list.end(), [](const Entry& a, const Entry& b) { return a.natural < b.natural; }); };
	std::shuffle(albums.begin(), albums.end(), random_);
	entries_.resize(index + 1);
	// The album being heard is heard out; the others follow, each whole and in its order; what
	// came before the entry in its own album is not lost either, and comes last.
	in_order(rest_of_album);
	for (Entry& e : rest_of_album) entries_.push_back(std::move(e));
	for (auto& album : albums) {
		in_order(album.second);
		for (Entry& e : album.second) entries_.push_back(std::move(e));
	}
	in_order(before_in_album);
	for (Entry& e : before_in_album) entries_.push_back(std::move(e));
}

void Session::play(std::vector<QueueItem> items, size_t index, double seconds) {
	{
		std::lock_guard lock(mutex_);
		entries_.clear();
		for (QueueItem& item : items) {
			item.id = next_id_++;
			entries_.push_back({std::move(item), next_natural_++});
		}
		if (index >= entries_.size()) index = 0;
		if (shuffle_ != Shuffle::Off && !entries_.empty()) {
			std::rotate(entries_.begin(), entries_.begin() + (long)index, entries_.begin() + (long)index + 1);   // that entry first
			index = 0;
			shuffle_behind(0);
		}
		queue_changed();
		player_.play_queue(for_player(), index, std::max(0.0, seconds));
	}
	if (events_.on_queue) events_.on_queue();
}

void Session::append(std::vector<QueueItem> items) {
	{
		std::lock_guard lock(mutex_);
		const size_t at = place_to_go_by(), were = entries_.size();
		for (QueueItem& item : items) {
			item.id = next_id_++;
			entries_.push_back({std::move(item), next_natural_++});
		}
		if (shuffle_ != Shuffle::Off) shuffle_behind(at < were ? at : 0);
		push_queue(SIZE_MAX);
	}
	if (events_.on_queue) events_.on_queue();
}

void Session::play_next(std::vector<QueueItem> items) {
	{
		std::lock_guard lock(mutex_);
		size_t at = place_to_go_by();
		at = at < entries_.size() ? at + 1 : 0;
		// (All at once: one by one, each moved all that lie behind it, for seconds in a queue of a whole library, and
		// the player waited for this lock meanwhile until the music ran dry.)
		std::vector<Entry> coming;
		coming.reserve(items.size());
		for (QueueItem& item : items) {
			item.id = next_id_++;
			coming.push_back({std::move(item), next_natural_++});
		}
		entries_.insert(entries_.begin() + (long)at, std::make_move_iterator(coming.begin()), std::make_move_iterator(coming.end()));
		push_queue(SIZE_MAX);
	}
	if (events_.on_queue) events_.on_queue();
}

void Session::remove(uint64_t id) {
	{
		std::lock_guard lock(mutex_);
		const size_t at = place_of(id);
		if (at >= entries_.size()) return;
		entries_.erase(entries_.begin() + (long)at);
		// If it was the one being heard, the one that followed it is next (now at its place).
		push_queue(at < entries_.size() ? at : SIZE_MAX);
	}
	if (events_.on_queue) events_.on_queue();
}

size_t Session::remove(const std::vector<uint64_t>& ids) {
	size_t went = 0;
	{
		std::lock_guard lock(mutex_);
		const std::unordered_set<uint64_t> gone(ids.begin(), ids.end());
		const size_t heard = place_to_go_by();             // (or asked for, or to go on with)
		size_t before_heard = 0;
		std::vector<Entry> kept;
		for (size_t i = 0; i < entries_.size(); ++i) {
			if (!gone.count(entries_[i].item.id)) continue;
			++went;
			if (i < heard) ++before_heard;
		}
		if (went == 0) return 0;
		kept.reserve(entries_.size() - went);
		for (Entry& e : entries_)
			if (!gone.count(e.item.id)) kept.push_back(std::move(e));
		entries_ = std::move(kept);
		// If the one being heard goes, the first that followed it and stays is next.
		const size_t instead = heard - before_heard;
		push_queue(instead < entries_.size() ? instead : SIZE_MAX);
	}
	if (events_.on_queue) events_.on_queue();
	return went;
}

void Session::relocate(const std::string& from, const std::string& to) {
	const std::string old_base = from == "/" ? std::string() : from, new_base = to == "/" ? std::string() : to;
	const auto moved = [&](std::string& path) {
		if (path.size() <= old_base.size() + 1 || path.compare(0, old_base.size(), old_base) != 0 || path[old_base.size()] != '/') return false;
		path = new_base + path.substr(old_base.size());
		return true;
	};
	const auto move = [&](TrackRef& ref) {
		const bool sheet = moved(ref.sheet);
		return moved(ref.path) || sheet;
	};
	{
		std::lock_guard lock(mutex_);
		bool any = false;
		for (Entry& e : entries_) any = move(e.item.ref) || any;
		if (!any) return;
		move(current_item_.ref);
		push_queue(SIZE_MAX);
	}
	if (events_.on_queue) events_.on_queue();
}

void Session::rename(const std::function<bool(QueueItem&)>& change) {
	{
		std::lock_guard lock(mutex_);
		bool any = false;
		for (Entry& e : entries_) {
			const TrackRef ref = e.item.ref;
			const uint64_t id = e.item.id;
			if (!change(e.item)) continue;
			e.item.ref = ref;      // what it is stays what it is
			e.item.id = id;
			any = true;
			if (id == current_id_) {
				current_item_.title = e.item.title;
				current_item_.artist = e.item.artist;
				current_item_.album = e.item.album;
			}
		}
		if (!any) return;
		queue_changed();
	}
	if (events_.on_queue) events_.on_queue();
}

void Session::move(uint64_t id, size_t to) {
	{
		std::lock_guard lock(mutex_);
		const size_t at = place_of(id);
		if (at >= entries_.size()) return;
		to = std::min(to, entries_.size() - 1);
		if (to == at) return;
		Entry moved = std::move(entries_[at]);
		entries_.erase(entries_.begin() + (long)at);
		entries_.insert(entries_.begin() + (long)to, std::move(moved));
		push_queue(SIZE_MAX);
	}
	if (events_.on_queue) events_.on_queue();
}

size_t Session::move_next(const std::vector<uint64_t>& ids) {
	size_t moved_count = 0;
	{
		std::lock_guard lock(mutex_);
		const std::unordered_set<uint64_t> moving(ids.begin(), ids.end());
		std::vector<Entry> moved, rest;
		const size_t here = place_to_go_by();
		const uint64_t stays = here < entries_.size() ? entries_[here].item.id : 0;
		for (Entry& e : entries_) {
			// The one being heard (or to go on from) stays where it is: "next" is behind it.
			if (moving.count(e.item.id) && e.item.id != stays) moved.push_back(std::move(e));
			else rest.push_back(std::move(e));
		}
		moved_count = moved.size();
		size_t at = 0;
		for (size_t i = 0; i < rest.size(); ++i)
			if (rest[i].item.id == stays) at = i + 1;
		rest.insert(rest.begin() + (long)at, std::make_move_iterator(moved.begin()), std::make_move_iterator(moved.end()));
		entries_ = std::move(rest);
		if (moved_count == 0) return 0;
		push_queue(SIZE_MAX);
	}
	if (events_.on_queue) events_.on_queue();
	return moved_count;
}

void Session::halt() { player_.halt(); }

void Session::clear() {
	{
		std::lock_guard lock(mutex_);
		entries_.clear();
		push_queue(SIZE_MAX);
	}
	if (events_.on_queue) events_.on_queue();
}

void Session::play_entry(uint64_t id, double seconds) {
	std::lock_guard lock(mutex_);
	const size_t at = place_of(id);
	if (at >= entries_.size()) return;
	player_.play_at(at, std::max(0.0, seconds));
}

void Session::restore(std::vector<QueueItem> items, size_t index, double seconds, Shuffle shuffle, const Hearing& heard, bool stop_after) {
	{
		std::lock_guard lock(mutex_);
		shuffle_ = shuffle;
		entries_.clear();
		for (QueueItem& item : items) {
			item.id = next_id_++;
			entries_.push_back({std::move(item), next_natural_++});
		}
		carried_ = {heard.entry != 0 && index < entries_.size() ? entries_[index].item.id : 0, heard.seconds, heard.counted};
		carried_from_ = seconds;
		queue_changed();
		player_.wait_at(for_player(), index, seconds, stop_after);
	}
	if (events_.on_queue) events_.on_queue();
}

Hearing hearing_of_place(const SessionState& before, const Hearing& heard) {
	return before.place >= 0 && (size_t)before.place < before.queue.size() && before.queue[(size_t)before.place].id == heard.entry ? heard : Hearing{};
}

void Session::take_over(const SessionState& before, const Hearing& heard, bool plays) {
	set_volume_db(before.volume_db);
	set_repeat(before.repeat);
	set_level_target(before.level_target);
	set_deemphasis(before.deemphasis);
	set_crossfade(before.crossfade);
	set_speed(before.speed);
	set_speed(before.talk_speed, true);
	set_level(before.level);
	if (before.queue.empty()) return set_shuffle_mode(before.shuffle_mode);
	const size_t at = before.place > 0 ? (size_t)before.place : 0;
	restore(before.queue, at, before.place_seconds, before.shuffle_mode, hearing_of_place(before, heard), before.place_is_last);
	if (plays && before.goes_on && !before.place_paused) resume();
}

void Session::resume() {
	std::lock_guard lock(mutex_);
	if (entries_.empty() || player_.standing().going) return;
	player_.go_on();
}

// With nothing playing there is no news from the player: whoever shows the place looks again.
void Session::next() {
	player_.next();
	if (events_.on_progress && !player_.standing().going) events_.on_progress();
}

void Session::previous() {
	player_.previous();
	if (events_.on_progress && !player_.standing().going) events_.on_progress();
}

void Session::seek_to(double seconds) {
	{
		std::lock_guard lock(mutex_);
		const bool going = player_.standing().going;
		if (!going && playing_) return;      // (stopped, and the track it was about is still being let go of)
		player_.seek_to(seconds);
		if (going) return;
	}
	if (events_.on_progress) events_.on_progress();
}

void Session::set_volume_db(double db) {
	player_.set_volume_db(db);
	if (events_.on_progress) events_.on_progress();
}

void Session::set_repeat(Player::Repeat repeat) {
	player_.set_repeat(repeat);
	if (events_.on_progress) events_.on_progress();
}

void Session::set_shuffle_mode(Shuffle mode) {
	{
		std::lock_guard lock(mutex_);
		if (mode == shuffle_) return;
		shuffle_ = mode;
		// What was played and what is being heard stay where they are; what comes is put in the
		// new order (or, with shuffling off, everything back in the order the queue was made in).
		const size_t at = place_to_go_by();
		if (mode != Shuffle::Off) shuffle_behind(at < entries_.size() ? at : 0);
		else std::stable_sort(entries_.begin(), entries_.end(), [](const Entry& a, const Entry& b) { return a.natural < b.natural; });
		push_queue(SIZE_MAX);
	}
	if (events_.on_queue) events_.on_queue();
}

void Session::set_level(LevelMode mode) {
	double target;
	{
		std::lock_guard lock(mutex_);
		if (mode == level_) return;
		level_ = mode;
		target = level_target_;
	}
	player_.set_level(mode, target);
	if (events_.on_progress) events_.on_progress();
}

void Session::set_level_target(double target_lufs) {
	LevelMode mode;
	{
		std::lock_guard lock(mutex_);
		if (target_lufs == level_target_) return;
		level_target_ = target_lufs;
		mode = level_;
	}
	player_.set_level(mode, target_lufs);
	if (events_.on_progress) events_.on_progress();
}

void Session::set_equaliser(std::shared_ptr<const EqProfile> profile) {
	if (profile && profile->empty()) profile.reset();
	{
		std::lock_guard lock(mutex_);
		if (profile == equaliser_) return;
		equaliser_ = profile;
	}
	player_.set_equaliser(std::move(profile));
	if (events_.on_progress) events_.on_progress();
}

std::shared_ptr<const EqProfile> Session::equaliser() const {
	std::lock_guard lock(mutex_);
	return equaliser_;
}

void Session::set_correction(std::shared_ptr<const Correction> correction) {
	if (correction && correction->empty()) correction.reset();
	{
		std::lock_guard lock(mutex_);
		if (correction == correction_) return;
		correction_ = correction;
	}
	player_.set_correction(std::move(correction));
	if (events_.on_progress) events_.on_progress();
}

std::shared_ptr<const Correction> Session::correction() const {
	std::lock_guard lock(mutex_);
	return correction_;
}

void Session::set_crossfeed(const CrossfeedSetting& setting) {
	const CrossfeedSetting next = setting.on() ? setting : CrossfeedSetting{};
	{
		std::lock_guard lock(mutex_);
		if (next == crossfeed_ && next.name == crossfeed_.name) return;
		crossfeed_ = next;
	}
	player_.set_crossfeed(next);
	if (events_.on_progress) events_.on_progress();
}

void Session::set_downmix_levels(const MixLevels& levels) {
	{
		std::lock_guard lock(mutex_);
		if (levels == downmix_levels_) return;
		downmix_levels_ = levels;
	}
	player_.set_downmix_levels(levels);
	if (events_.on_progress) events_.on_progress();
}

void Session::set_dsd_to_pcm(const DsdConversion& choice) {
	{
		std::lock_guard lock(mutex_);
		if (choice == dsd_to_pcm_) return;
		dsd_to_pcm_ = choice;
	}
	player_.set_dsd_to_pcm(choice);
	if (events_.on_progress) events_.on_progress();
}

void Session::set_deemphasis(bool on) {
	{
		std::lock_guard lock(mutex_);
		if (on == deemphasis_) return;
		deemphasis_ = on;
	}
	player_.set_deemphasis(on);
	if (events_.on_progress) events_.on_progress();
}

std::function<void(Player&)> Session::configuration() const {
	std::lock_guard lock(mutex_);
	return [equaliser = equaliser_, correction = correction_, crossfeed = crossfeed_, levels = downmix_levels_, dsd_to_pcm = dsd_to_pcm_,
	        deemphasis = deemphasis_, crossfade = crossfade_, speed = speed_, talk_speed = talk_speed_, to_dsd = to_dsd_, order = to_dsd_order_, upsampling = upsampling_, upsample_to = upsample_to_,
	        filter = filter_, streams = streams_, stays = dsd_stays_, level = level_, target = level_target_, volume = player_.standing().volume_db](Player& player) {
		if (equaliser) player.set_equaliser(equaliser);
		if (correction) player.set_correction(correction);
		if (crossfeed.on()) player.set_crossfeed(crossfeed);
		if (!levels.usual()) player.set_downmix_levels(levels);
		if (!dsd_to_pcm.usual()) player.set_dsd_to_pcm(dsd_to_pcm);
		if (!deemphasis) player.set_deemphasis(false);
		if (crossfade.on()) player.set_crossfade(crossfade);
		if (speed.on()) player.set_speed(speed);
		if (talk_speed.on()) player.set_speed(talk_speed, true);
		if (to_dsd != 0 || order != 0) player.set_dsd_output(to_dsd, order);
		if (stays) player.set_dsd_stays(true);
		if (upsampling) player.set_upsampling(true);
		if (!upsample_to.usual()) player.set_upsample_to(upsample_to);
		if (filter != ResampleFilter::Sharp) player.set_resample_filter(filter);
		if (!streams) player.set_stream_mode(Player::StreamMode::Off);
		if (level != LevelMode::Off) player.set_level(level, target);
		if (volume < 0.0) player.set_volume_db(volume);
	};
}

void Session::set_crossfade(const CrossfadeSetting& setting) {
	CrossfadeSetting next = setting;
	next.seconds = std::clamp(next.seconds, 0.0, kLongestCrossfade);
	{
		std::lock_guard lock(mutex_);
		if (next == crossfade_) return;
		crossfade_ = next;
	}
	player_.set_crossfade(next);
	if (events_.on_progress) events_.on_progress();
}

void Session::set_speed(const SpeedSetting& setting, bool talk) {
	const SpeedSetting next = setting.on() ? setting.held() : SpeedSetting{};
	{
		std::lock_guard lock(mutex_);
		SpeedSetting& kept = talk ? talk_speed_ : speed_;
		if (next == kept) return;
		kept = next;
	}
	player_.set_speed(next, talk);
	if (events_.on_progress) events_.on_progress();
}

void Session::set_dsd_output(uint32_t dsd_rate, unsigned order) {
	if (order != 7 && order != 5) order = 0;
	{
		std::lock_guard lock(mutex_);
		if (dsd_rate == to_dsd_ && order == to_dsd_order_) return;
		to_dsd_ = dsd_rate;
		to_dsd_order_ = order;
	}
	player_.set_dsd_output(dsd_rate, order);
	if (events_.on_progress) events_.on_progress();
}

void Session::set_dsd_stays(bool on) {
	{
		std::lock_guard lock(mutex_);
		if (on == dsd_stays_) return;
		dsd_stays_ = on;
	}
	player_.set_dsd_stays(on);
	if (events_.on_progress) events_.on_progress();
}

void Session::set_streams(bool on) {
	{
		std::lock_guard lock(mutex_);
		if (on == streams_) return;
		streams_ = on;
	}
	player_.set_stream_mode(on ? Player::StreamMode::Auto : Player::StreamMode::Off);
	if (events_.on_progress) events_.on_progress();
}

void Session::set_upsampling(bool on) {
	{
		std::lock_guard lock(mutex_);
		if (on == upsampling_) return;
		upsampling_ = on;
	}
	player_.set_upsampling(on);
	if (events_.on_progress) events_.on_progress();
}

void Session::set_upsample_to(const UpsampleTo& to) {
	{
		std::lock_guard lock(mutex_);
		if (to == upsample_to_) return;
		upsample_to_ = to;
	}
	player_.set_upsample_to(to);
	if (events_.on_progress) events_.on_progress();
}

void Session::set_resample_filter(ResampleFilter filter) {
	{
		std::lock_guard lock(mutex_);
		if (filter == filter_) return;
		filter_ = filter;
	}
	player_.set_resample_filter(filter);
	if (events_.on_progress) events_.on_progress();
}

void Session::set_stop_after(bool on) {
	player_.set_stop_after(on);
	if (events_.on_progress) events_.on_progress();
}

}  // namespace arietta
