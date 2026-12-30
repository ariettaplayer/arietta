<!--
SPDX-FileCopyrightText: 2026 Arietta contributors
SPDX-License-Identifier: GPL-3.0-or-later
-->
# Rules

A rule picks tracks from the library. Smart playlists are a name and a rule; `arietta-library
where RULE` lists what a rule finds and `arietta-play --where RULE` plays it.

```
rating >= 4 and not played in 30 days
(genre is jazz or genre is blues) and year < 1970 order by year, album
added in 2 weeks order by added down
unplayed and lossless order by random limit 2 hours
composer has bach and (dsd or rate >= 88.2)
```

## Conditions

Join conditions with `and`, `or` and `not`, and group them with brackets (`and` binds tighter
than `or`; brackets and `not` go up to 64 within each other). A condition is one of:

| Kind | Names | Followed by |
|---|---|---|
| word | `rated`, `unrated`, `played`, `unplayed`, `lossless`, `lossy`, `dsd`, `pcm`, `mono`, `stereo`, `multichannel`, `compilation`, `guessed` (names taken from the file name, not from tags) | nothing |
| text | `title`, `artist`, `albumartist`, `album`, `composer`, `conductor`, `lyricist`, `performer`, `genre`, `label`, `work`, `comment`, `format`, `path` | `is`, `is not`, `has`, `starts` or `ends`, then the text (quoted if it has spaces) |
| number | `year`, `rating` (0 to 5, halves count), `plays`, `skips`, `track`, `disc`, `length` (seconds or `4:30`), `rate` (kHz), `bits`, `channels`, `bitrate` | `=`, `!=`, `<`, `<=`, `>`, `>=`, then the number |
| time | `added`, `played` | `in 30 days` (or weeks, months, years), `before 2025-06-01`, `after 2025` |
| a field of the files | `tag` and the field's name (`mood`, `grouping`, a field of your own) | nothing (the track has it), or `is`, `is not`, `has`, `starts` or `ends` and a text |
| a playlist | `in` (or `in playlist`) and the playlist's name | nothing; `not in` for what is not in it |

- Text comparisons ignore capitals and accents.
- For people and genres, `is` means "one of them is exactly that": a track by two artists is by
  each of them.
- A track with no known year matches no year condition.
- `not played in 90 days` includes tracks that were never played.
- `tag` asks about the fields Arietta keeps under no name of its own: `tag mood is calm`,
  `tag grouping has live`. Field names are as the files have them, in any capitals.
- `in Favourites` finds what is in that playlist. For a playlist that keeps itself, that is
  what its rule finds now, with its order and limit: `in "Two hours at random" and lossless`.
  A rule cannot ask for what is in its own playlist, not even by way of others, and playlists
  within each other's rules go eight deep at most.

## Order and limit

`order by` takes one or more of `title`, `artist`, `album`, `year`, `added`, `played`, `plays`,
`skips`, `rating`, `length`, `rate`, `bits`, `format`, `path`, `random`, separated by commas, each
optionally followed by `down` (highest or latest first). Without it, tracks come in library
order. `random` changes once a day, so a list doesn't reshuffle every time you look at it.

`limit 50` keeps the first 50 tracks; `limit 90 minutes` keeps as many as fit into that time.

A disc with both a stereo and a multichannel version appears once, in stereo, unless the rule
asks about channels (`multichannel`, `channels > 2`).
