// SPDX-FileCopyrightText: 2026 Arietta contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// An example of everything that can be said of the way from the file to the device (engine/phrase.h), in each of its
// forms. PathWords.* go through them in every language, and fail where a phrase has no example here.
#include "engine/phrase.h"

#include <vector>

inline std::vector<arietta::Fact> example_facts() {
	using arietta::fact;
	using P = arietta::Phrase;
	const std::string dac = "Example DAC", other = "Second DAC";
	return {
	    fact(P::DsdByFfmpeg),
	    fact(P::DsdToPcm, {64, 88200, 22000, 60000, 0}), fact(P::DsdToPcm, {128, 176400, 40000, 80000, 1}),
	    fact(P::Dithered, {24, 16, 0}), fact(P::Dithered, {24, 16, 1}), fact(P::Dithered, {0, 16, 0}), fact(P::Dithered, {0, 24, 1}),
	    fact(P::Resampled, {44100, 48000, 20000, 22050, 0}), fact(P::Resampled, {44100, 96000, 20000, 22050, 1}), fact(P::Resampled, {96000, 48000, 19000, 20100, 2}),
	    fact(P::MonoOnBoth), fact(P::Placed, {6}, {"stereo"}), fact(P::Placed, {4}, {"mono"}), fact(P::DeviceOrder),
	    fact(P::MixedDown, {0, 0, 0, 0, 0, 0}, {"quad", "stereo"}), fact(P::MixedDown, {1, 0, 0, 0, 0, 7.7}, {"5.1", "stereo"}),
	    fact(P::MixedDown, {2, 1, -4.5, 1, -6, 9.5}, {"7.1", "stereo"}), fact(P::MixedDown, {1, 1, -6, 2, 0, 3.5}, {"5.1", "stereo"}),
	    fact(P::Equalised, {1, 0}, {""}), fact(P::Equalised, {2, 6.1}, {"Example HP-1"}), fact(P::Equalised, {10, 5.4}, {"Example HP-1"}),
	    fact(P::Corrected, {31, 44100, 44100, 0, 0, 0}, {"Example room"}), fact(P::Corrected, {1, 48000, 48000, 0, 0, 0}, {""}),
	    fact(P::Corrected, {65536, 44100, 96000, 22050, 0, 3.2}, {"Example room"}), fact(P::Corrected, {131073, 96000, 44100, 0, 20000, 1.5}, {"Example room"}),
	    fact(P::MadeMono), fact(P::Crossfed, {650, 9.5, 0.6}, {"light"}), fact(P::Crossfed, {700, 6, 0.8}, {"medium"}), fact(P::Crossfed, {700, 4.5, 0.9}, {"strong"}), fact(P::Crossfed, {500, 5, 0.7}, {""}),
	    fact(P::MadeIntoDsd, {44100, 64, 20000, 0, 7, 0, 20000}), fact(P::MadeIntoDsd, {48000, 128, 21800, 1, 8, 1, 35000}), fact(P::MadeIntoDsd, {96000, 128, 19000, 2, 5, 0, 30000}),
	    fact(P::VolumeBeforeDsd, {-6}), fact(P::SilentBeforeDsd), fact(P::Deemphasised),
	    fact(P::SpedUp, {1.5, 0}), fact(P::SpedUp, {0.75, 1}), fact(P::SpedUp, {1.25, -5}), fact(P::SpedUp, {1, 2}), fact(P::SpedUp, {1, -1}), fact(P::SpedUp, {1, 0.5}), fact(P::SpedUp, {1, -12}),
	    fact(P::Crossfaded, {4}),
	    fact(P::Levelled, {-7.2, 0, 0, 0}), fact(P::Levelled, {-7.2, 1, 0, 0}), fact(P::Levelled, {2.1, 0, 1, 5.3}), fact(P::Levelled, {2.1, 1, 1, 5.3}), fact(P::Levelled, {3, 1, 0, 0}),
	    fact(P::RoomForPeaks, {-1.2, 0, 0}), fact(P::RoomForPeaks, {-1.2, 1, 0}), fact(P::RoomForPeaks, {-1.2, 0, 1}), fact(P::RoomForPeaks, {-1.2, 1, 1}),

	    fact(P::NotMeasuredDisc), fact(P::LoudnessNotKnown), fact(P::DsdAsDsd),

	    fact(P::NoSound), fact(P::NativeDsd, {}, {dac, "DSD_U32_BE"}), fact(P::NativeDsd, {}, {dac, ""}), fact(P::NativeDsd, {}, {"", ""}),
	    fact(P::Dop, {176400}, {dac}), fact(P::Dop, {352800}, {""}),
	    fact(P::CodedStream, {1}, {dac, "Dolby Digital Plus", "Atmos"}), fact(P::CodedStream, {0}, {dac, "DTS", ""}), fact(P::CodedStream, {1}, {"", "Dolby Digital", ""}),
	    fact(P::BitPerfect, {44100}, {dac, "S32LE"}), fact(P::BitPerfect, {96000}, {dac, ""}), fact(P::BitPerfect, {96000}, {"", ""}),
	    fact(P::Unprocessed, {44100}, {dac, "S32LE"}), fact(P::Unprocessed, {48000}, {"", ""}),
	    fact(P::PcmTo, {48000}, {dac}), fact(P::PcmTo, {44100}, {""}),

	    fact(P::OverBluetooth), fact(P::NoSoundDevice, {}, {"Example filter"}), fact(P::EncodedByAlsa, {}, {"Dolby Digital"}), fact(P::NotOpenForDsd), fact(P::OtherOutputsDsd, {}, {dac}),
	    fact(P::GoesAlsoTo, {}, {other}), fact(P::GoesAlsoTo, {}, {other, "Third DAC"}), fact(P::ChannelsCrossed), fact(P::SystemResamples, {44100, 48000}), fact(P::FollowsClock, {}, {other}),
	    fact(P::OpenForDsd), fact(P::DriverResamples, {48000}), fact(P::FewerBits, {16, 24}, {"S16LE"}),
	    fact(P::ToMoreChannels, {1, 4}), fact(P::ToMoreChannels, {2, 6}), fact(P::ToMoreChannels, {5, 8}), fact(P::SystemMixesDown, {6, 2}), fact(P::SystemMixesDown, {2, 1}),
	    fact(P::OtherSpeakers, {}, {"5.1", "quad"}), fact(P::FloatMixer), fact(P::MutedHere),
	    fact(P::VolumeHere, {0.5, 0, 0}), fact(P::VolumeHere, {0.25, 24, 0}), fact(P::VolumeHere, {0.25, 16, 1}), fact(P::VolumeHere, {0, 0, 0}), fact(P::VolumeHere, {0.999, 24, 0}),
	    fact(P::ReducedHere, {16, 0}), fact(P::ReducedHere, {16, 1}), fact(P::VolumeGliding), fact(P::StreamMuted),
	    fact(P::StreamVolume, {0.5, 0.5}), fact(P::StreamVolume, {0.25, 0.5}), fact(P::StreamVolume, {0.5, 1}), fact(P::StreamVolume, {1, 1.5}), fact(P::StreamVolume, {1, 1.001}),
	    fact(P::DeviceMuted), fact(P::DeviceVolume, {0.125, 0.125}), fact(P::DeviceVolume, {0, 0.5}),
	    fact(P::SystemAddsNoise), fact(P::SystemFilters), fact(P::SystemDithers, {}, {"triangular"}), fact(P::SharedWith, {}, {"Example Browser"}), fact(P::SharedWith, {}, {"Example Browser", "Example Chat"}),
	    fact(P::PassedOn, {}, {dac, other}), fact(P::PassedOn, {}, {dac, other, "Third DAC"}),

	    fact(P::WhichDevice), fact(P::DeviceFormat), fact(P::ChannelLinks, {2, 1}), fact(P::ChannelLinks, {6, 2}), fact(P::ChannelLinks, {8, 5}), fact(P::ChannelLinks, {2, 0}),
	    fact(P::SystemRate), fact(P::WhoseClock), fact(P::DeviceRate), fact(P::StreamVolumeUnknown), fact(P::DeviceVolumeUnknown),
	    fact(P::WindowsEffects, {}, {dac}), fact(P::WindowsLimiter), fact(P::AlsaSoftVolume), fact(P::AlsaPlugin, {}, {"example"}), fact(P::SoundServer, {}, {"PulseAudio"}), fact(P::AlsaMixer),
	    fact(P::AsioToWindows, {}, {"Example ASIO"}), fact(P::AsioToEngine, {}, {"Example ASIO"}), fact(P::AsioKernelStreaming, {}, {"Example ASIO"}), fact(P::AsioToJack, {}, {"Example ASIO"}), fact(P::AsioMixer, {}, {"Example ASIO"}),

	    fact(P::Direct), fact(P::AsioAlone), fact(P::AsioThrough, {}, {"Example ASIO"}), fact(P::WindowsExclusive), fact(P::WindowsShared),

	    fact(P::OwnControlMuted), fact(P::OwnControl, {-12, -12, 0}), fact(P::OwnControl, {-12.5, -10, 0}), fact(P::OwnControl, {-6, -6, 1}),
	};
}
