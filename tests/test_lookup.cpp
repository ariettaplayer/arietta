// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// Finding the listener's album among the editions a catalogue lists (lookup.h): on made-up
// albums; nothing here asks anybody anything.
#include <gtest/gtest.h>

#include <string>
#include <vector>

#include "library/lookup.h"

using namespace arietta;

namespace {

using Names = std::vector<std::string>;

LookupTrack track(int number, const std::string& title, double seconds, const std::string& artist = "Brass Tacks", int disc = 1) {
	LookupTrack t;
	t.disc = disc;
	t.number = number;
	t.title = title;
	t.artist = artist;
	t.seconds = seconds;
	return t;
}

// The listener's album: five tracks, their titles typed carelessly.
LookupAlbum mine() {
	LookupAlbum a;
	a.title = "loud and clear";
	a.artist = "Brass Tacks";
	a.tracks = {track(1, "loud & clear", 241), track(2, "Tacks", 187), track(3, "hammer down", 305), track(4, "Nine To Nowhere", 222), track(5, "Pocket change", 268)};
	return a;
}

LookupRelease edition(const std::string& id, const std::string& title, std::vector<LookupTrack> tracks = {}) {
	LookupRelease r;
	r.id = id;
	r.group = "group-1";
	r.title = title;
	r.artist = "Brass Tacks";
	r.date = "1994-03-07";
	r.first_date = "1976-05";
	r.format = "CD";
	r.status = "Official";
	r.tracks = (int)tracks.size();
	r.tracklist = std::move(tracks);
	r.catalogue_score = 100;
	return r;
}

std::vector<LookupTrack> right_tracks() {
	return {track(1, "Loud and Clear", 242), track(2, "Tacks", 186), track(3, "Hammer Down", 306), track(4, "Nine to Nowhere", 222), track(5, "Pocket Change", 267)};
}

}  // namespace

TEST(Lookup, TheQuestion) {
	EXPECT_EQ(lookup_question("Loud and Clear", "Brass Tacks"), "release:\"Loud and Clear\" AND artist:\"Brass Tacks\"");
	// What means something inside quotes is written out; a line break is a space.
	EXPECT_EQ(lookup_question("Say \"Yes\"\\No\nMore", "A"), "release:\"Say \\\"Yes\\\"\\\\No More\" AND artist:\"A\"");
	// Nobody in particular is not asked for by name.
	EXPECT_EQ(lookup_question("Harbour Town", "Various Artists"), "release:\"Harbour Town\"");
	EXPECT_EQ(lookup_question("Harbour Town", ""), "release:\"Harbour Town\"");
}

TEST(Lookup, HowAlikeTwoNamesAre) {
	EXPECT_DOUBLE_EQ(names_alike("Loud and Clear", "loud AND clear"), 1.0);
	EXPECT_DOUBLE_EQ(names_alike("Nocturnes", "Nocturnès!"), 1.0);                       // capitals, accents and signs aside
	EXPECT_DOUBLE_EQ(names_alike("Loud and Clear", "Loud and Clear (Remastered)"), 0.8);
	EXPECT_GT(names_alike("Loud and Clear", "Clear and Loud"), 0.6);
	EXPECT_LT(names_alike("Loud and Clear", "Quiet Nights"), 0.1);
	EXPECT_DOUBLE_EQ(names_alike("", ""), 1.0);
	EXPECT_DOUBLE_EQ(names_alike("Something", ""), 0.0);
}

// The edition the listener has is told by its tracks: as many, and as long.
TEST(Lookup, TheEditionThatFits) {
	const LookupAlbum album = mine();
	const LookupRelease same = edition("same", "Loud and Clear", right_tracks());
	std::vector<LookupTrack> more = right_tracks();
	more.push_back(track(6, "Loud and Clear (single version)", 201));
	more.push_back(track(7, "Tacks (live)", 240));
	const LookupRelease longer = edition("longer", "Loud and Clear", more);
	std::vector<LookupTrack> cut = right_tracks();
	for (LookupTrack& t : cut) t.seconds -= 40;                                           // another mix: every track much shorter
	const LookupRelease other_mix = edition("mix", "Loud and Clear", cut);
	const LookupRelease another = edition("another", "Clear Skies", {track(1, "One", 200), track(2, "Two", 210), track(3, "Three", 190), track(4, "Four", 230), track(5, "Five", 260)});

	const LookupFit fit = lookup_fit(album, same);
	EXPECT_EQ(fit.words, "5 tracks, as yours; lengths within 1 second");
	EXPECT_GE(fit.score, 95);
	const LookupFit longer_fit = lookup_fit(album, longer);
	EXPECT_EQ(longer_fit.words, "7 tracks (yours has 5); lengths within 1 second");
	EXPECT_LT(longer_fit.score, fit.score);
	const LookupFit mix_fit = lookup_fit(album, other_mix);
	EXPECT_EQ(mix_fit.words, "5 tracks, as yours; lengths differ by up to 41 seconds");
	EXPECT_LT(mix_fit.score, longer_fit.score);                                           // the right number of the wrong tracks is the worse sign
	EXPECT_LT(lookup_fit(album, another).score, mix_fit.score);
	EXPECT_LT(lookup_fit(album, another).score, 50);

	// Before its tracks are known an edition is judged by what the search says of it: names and the number of tracks.
	LookupRelease listed = edition("listed", "Loud and Clear");
	listed.tracks = 5;
	EXPECT_EQ(lookup_fit(album, listed).words, "5 tracks, as yours");
	LookupRelease listed_longer = listed;
	listed_longer.tracks = 12;
	EXPECT_GT(lookup_fit(album, listed).score, lookup_fit(album, listed_longer).score);
	EXPECT_LT(lookup_fit(album, listed).score, fit.score);                                // knowing the lengths says more
	// An edition that was never sold as one counts for a little less; and DSD files are likelier a disc of that kind.
	LookupRelease pirate = same;
	pirate.status = "Bootleg";
	EXPECT_LT(lookup_fit(album, pirate).score, lookup_fit(album, [&] { LookupRelease r = same; r.title = "Loud and Clear!"; return r; }()).score);
	LookupAlbum dsd = album;
	dsd.dsd = true;
	LookupRelease disc = listed;
	disc.format = "Hybrid SACD";
	EXPECT_GT(lookup_fit(dsd, disc).score, lookup_fit(dsd, listed).score);
	EXPECT_LT(lookup_fit(album, disc).score, lookup_fit(album, listed).score);
	// Nothing to compare: nothing said, and no fault.
	EXPECT_EQ(lookup_fit(LookupAlbum{}, LookupRelease{}).words, "");
}

TEST(Lookup, WhichTrackIsWhich) {
	const LookupAlbum album = mine();
	// As many as the listener has: the first is the first, whatever the titles say.
	std::vector<LookupTrack> renamed = right_tracks();
	renamed[1].title = "Something Else Entirely";
	EXPECT_EQ(lookup_pairs(album, edition("a", "x", renamed)), (std::vector<int>{0, 1, 2, 3, 4}));
	// More of theirs: each of the listener's is the one it is most like.
	std::vector<LookupTrack> more = {track(1, "Intro", 31), track(2, "Loud and Clear", 242), track(3, "Tacks", 186), track(4, "Hammer Down", 306), track(5, "Interlude", 45),
	                                 track(6, "Nine to Nowhere", 222), track(7, "Pocket Change", 267)};
	EXPECT_EQ(lookup_pairs(album, edition("b", "x", more)), (std::vector<int>{1, 2, 3, 5, 6}));
	// Fewer: what is not there is not there.
	std::vector<LookupTrack> fewer = {track(1, "Loud and Clear", 242), track(2, "Hammer Down", 306), track(3, "Pocket Change", 267)};
	EXPECT_EQ(lookup_pairs(album, edition("c", "x", fewer)), (std::vector<int>{0, -1, 1, -1, 2}));
	// The listener's files without numbers or in another order, theirs on two discs.
	LookupAlbum loose = album;
	for (LookupTrack& t : loose.tracks) t.number = 0;
	std::vector<LookupTrack> two_discs = {track(1, "Hammer Down", 306, "Brass Tacks", 2), track(2, "Nine to Nowhere", 222, "Brass Tacks", 2), track(3, "Pocket Change", 267, "Brass Tacks", 2),
	                                      track(1, "Loud and Clear", 242), track(2, "Tacks", 186)};
	EXPECT_EQ(lookup_pairs(loose, edition("d", "x", two_discs)), (std::vector<int>{3, 4, 0, 1, 2}));
	EXPECT_EQ(lookup_pairs(album, edition("e", "x")), (std::vector<int>{-1, -1, -1, -1, -1}));
}

TEST(Lookup, TheNamesToTake) {
	LookupRelease same = edition("same", "Loud and Clear", right_tracks());
	same.genres = {"hard bop", "jazz-funk", "jazz"};
	same.tracklist[1].artist = "Brass Tacks feat. A Guest";
	const LookupNames names = lookup_names(mine(), same);
	EXPECT_EQ(names.title, "Loud and Clear");
	EXPECT_EQ(names.artist, "Brass Tacks");
	EXPECT_EQ(names.year, "1976");                                                        // of the album's first edition, not of this pressing
	EXPECT_EQ(names.genre, "Hard Bop; Jazz-Funk");
	ASSERT_EQ(names.tracks.size(), 5u);
	EXPECT_TRUE(names.tracks[0].found);
	EXPECT_EQ(names.tracks[0].title, "Loud and Clear");
	EXPECT_EQ(names.tracks[0].number, 1);
	EXPECT_EQ(names.tracks[1].artist, "Brass Tacks feat. A Guest");
	EXPECT_EQ(names.tracks[3].title, "Nine to Nowhere");
	// Without a first edition known, this one's year; without any, none.
	same.first_date.clear();
	EXPECT_EQ(lookup_names(mine(), same).year, "1994");
	same.date = "unknown";
	EXPECT_EQ(lookup_names(mine(), same).year, "");
	// A track of the listener's that the edition does not have gets no name from it.
	std::vector<LookupTrack> fewer = {track(1, "Loud and Clear", 242), track(2, "Hammer Down", 306), track(3, "Pocket Change", 267)};
	const LookupNames some = lookup_names(mine(), edition("c", "Loud and Clear", fewer));
	EXPECT_TRUE(some.tracks[0].found);
	EXPECT_FALSE(some.tracks[1].found);
	EXPECT_EQ(some.tracks[2].title, "Hammer Down");
	EXPECT_EQ(some.tracks[2].number, 2);
	EXPECT_EQ(genre_name("cool jazz"), "Cool Jazz");
	EXPECT_EQ(genre_name("r&b"), "R&B");
	EXPECT_EQ(genre_name("singer-songwriter"), "Singer-Songwriter");
}

// A CD of a set of two: the disc the catalogue knows by the CD's own name, or else the one whose
// tracks are as many and as long as the CD's; its tracks alone, numbered on it.
TEST(Lookup, OneDiscOfASet) {
	std::vector<LookupTrack> both = {track(1, "Elsewhere", 100), track(2, "Not Here", 90)};
	for (const LookupTrack& t : right_tracks()) {
		LookupTrack second = t;
		second.disc = 2;
		both.push_back(second);
	}
	LookupRelease set = edition("set", "Loud and Clear", both);
	set.discs = 2;
	set.disc_ids = {{1, {"firstDiscId"}}, {2, {"pressingA", "pressingB"}}};
	LookupAlbum cd = mine();
	cd.title.clear();
	cd.artist.clear();

	const LookupRelease named = one_disc(set, "pressingB", cd);
	EXPECT_TRUE(named.exact_disc);
	EXPECT_EQ(named.disc, 2);
	ASSERT_EQ(named.tracklist.size(), 5u);
	EXPECT_EQ(named.tracks, 5);
	EXPECT_EQ(named.tracklist[0].title, "Loud and Clear");
	EXPECT_EQ(named.tracklist[0].disc, 1);
	EXPECT_EQ(lookup_names(cd, named).tracks[4].title, "Pocket Change");

	// A pressing the catalogue does not know by name: by the tracks.
	const LookupRelease by_tracks = one_disc(set, "unknownPressing", cd);
	EXPECT_FALSE(by_tracks.exact_disc);
	EXPECT_EQ(by_tracks.disc, 2);
	EXPECT_EQ(by_tracks.tracklist.size(), 5u);
	EXPECT_GE(lookup_fit(cd, by_tracks).score, 50);

	// The first disc's name: the first disc, though its tracks fit worse.
	const LookupRelease first = one_disc(set, "firstDiscId", cd);
	EXPECT_EQ(first.disc, 1);
	EXPECT_EQ(first.tracklist.size(), 2u);
}
