#!/bin/sh
# SPDX-FileCopyrightText: 2026 Arietta contributors
# SPDX-License-Identifier: GPL-3.0-or-later
# FFmpeg as Arietta uses it, for the builds that carry an FFmpeg of their own (the Flatpak and
# Windows), run in FFmpeg's source folder or in a build folder with FFMPEG_SOURCE naming it:
#   [FFMPEG_SOURCE=DIR] sh .../packaging/ffmpeg/configure.sh PREFIX [--for-tests] [MORE OPTIONS...]
# Arietta uses libavformat, libavcodec and libavutil to read and decode audio: from a file of
# music, from the sound track of a film, from a station on the network. So: every audio decoder
# FFmpeg has of its own (read from its libavcodec, so that a newer FFmpeg brings its new
# ones), the parsers of audio, the containers of music and of films, HTTP and
# HTTPS with HLS; no video decoder, nothing that shows or plays (avdevice), no filters, no
# scaling (libswresample stays: the Opus decoder needs it). The encoders and muxers of the converter
# (library/convert.h): FLAC, ALAC and AAC in MP4, WAV, and Opus and MP3 where the caller builds with
# libopus and LAME (--enable-libopus --enable-libmp3lame). --for-tests adds those the tests make
# their material with (Dolby and DTS frames, a station's segments, a film). LGPL: nothing that
# needs --enable-gpl (LAME and libopus are LGPL and BSD). Threads and TLS are named by
# the caller (--enable-pthreads --enable-gnutls on Linux, --enable-w32threads --enable-schannel
# on Windows), since everything found by itself is switched off.
set -eu
prefix=$1
shift
material=
if [ "${1:-}" = --for-tests ]; then
	material="--enable-encoder=ac3,eac3,dca,truehd,mp2 --enable-muxer=spdif,matroska"
	shift
fi
src=${FFMPEG_SOURCE:-.}
[ -f "$src/libavcodec/allcodecs.c" ] || { echo "run this in FFmpeg's source folder, or name it in FFMPEG_SOURCE" >&2; exit 1; }

# Its own audio decoders: those in the file's sections of audio, and those that stand among the
# others there but whose definition says that they are audio (Speex, SMPTE 302M, DV's, RKA).
decoders=$(awk '
	list {
		if (/^\/\* external libraries \*\//) exit
		if (/^\/\* (audio codecs|PCM codecs|DPCM codecs|ADPCM codecs) \*\//) on = 1
		else if (/^\/\* /) on = 0
		if (/_decoder;/) {
			sub(/.*ff_/, ""); sub(/_decoder;.*/, "")
			if (on || ($0 in audio)) print
		}
		next
	}
	/^const FFCodec ff_[a-z0-9_]+_decoder = \{/ {name = $3; sub(/^ff_/, "", name); sub(/_decoder$/, "", name)}
	name != "" && /AVMEDIA_TYPE_AUDIO/ {audio[name] = 1; name = ""}
	/^\};/ {name = ""}
' "$src"/libavcodec/*.c "$src"/libavcodec/*/*.c list=1 "$src/libavcodec/allcodecs.c" | sort -u | paste -s -d, -)
# What Arietta says it plays (is_audio_file in library/probe.cpp) must be among them: a kind of file
# whose decoder is missing would be taken into the library and not play.
for one in aac ac3 alac ape dca eac3 flac mp1 mp2 mp3 mpc7 mpc8 opus pcm_s16le shorten speex truehd tta vorbis wavpack wmalossless wmapro wmav1 wmav2; do
	case ",$decoders," in
		*",$one,"*) ;;
		*) echo "FFmpeg's decoder $one was not found in libavcodec" >&2; exit 1 ;;
	esac
done

# Containers: of music (and DSD: dsf, iff, wsd), of Dolby and DTS streams, of films (matroska,
# mov, mpegts, mpegps, avi, asf, flv), of stations (hls, and the raw streams they send), and
# spdif, without which the WAV reader does not see Dolby or DTS in a WAV's samples.
demuxers=aac,ac3,ac4,aea,aiff,amr,amrnb,amrwb,apac,ape,aptx,aptx_hd,asf,ast,au,avi,bonk,caf,dsf,dts,dtshd,eac3,flac,flv,gsm,hls,iamf,iff,ircam,loas,matroska,mlp,mov,mp3,mpc,mpc8,mpegps,mpegts,ogg,oma,osq,qoa,rka,rm,shorten,spdif,tak,truehd,tta,voc,vqf,w64,wav,wsd,wv,xwma
# Tracker modules (MOD, XM, IT, S3M...) where the caller builds with libopenmpt.
case " $* " in *" --enable-libopenmpt "*) demuxers="$demuxers,libopenmpt" ;; esac
# What the converter writes (engine/encoder.h).
encoders=flac,alac,aac,pcm_s16le,pcm_s24le,pcm_s32le,pcm_f32le
case " $* " in *" --enable-libopus "*) encoders="$encoders,libopus" ;; esac
case " $* " in *" --enable-libmp3lame "*) encoders="$encoders,libmp3lame" ;; esac
muxers=flac,ipod,mp3,ogg,opus,wav
parsers=aac,aac_latm,ac3,amr,cook,dca,dolby_e,dvaudio,flac,g723_1,g729,gsm,mlp,mpegaudio,opus,sbc,sipr,tak,vorbis,xma
# subfile: a chapter of a DVD image is read as a stretch of the image (dvd_image.h).
protocols=file,pipe,http,https,httpproxy,tcp,tls,crypto,data,subfile

exec "$src/configure" --prefix="$prefix" \
	--enable-shared --disable-static \
	--disable-programs --disable-doc \
	--disable-avdevice --disable-avfilter --disable-swscale \
	--disable-everything --disable-autodetect \
	--enable-decoder="$decoders" \
	--enable-demuxer="$demuxers" \
	--enable-parser="$parsers" \
	--enable-encoder="$encoders" \
	--enable-muxer="$muxers" \
	--enable-protocol="$protocols" \
	--enable-zlib \
	$material "$@"
