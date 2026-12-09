/*
obs-multireplay — broadcast-style instant replay for OBS Studio
Copyright (C) 2026 obs-multireplay contributors
SPDX-License-Identifier: GPL-2.0-or-later

Pure logic for the independent Multiview Camera OBS sources
("multireplay_mv_camera") and timeline scrub throttling.

Header-only and free of OBS/Qt types so it is unit-tested standalone alongside
camera-dedup.hpp and world-timecode.hpp.
*/

#pragma once

#include "session-clock.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <utility>

namespace multireplay {

inline constexpr const char *kMvCameraSourceId = "multireplay_mv_camera";
inline constexpr const char *kReplayChannelSourceId = "multireplay_channel";
inline constexpr const char *kMvCameraSettingKey = "camera_index";
inline constexpr int kMvMaxCameras = 8;

inline int clampCameraIndex1(int cam1)
{
	return std::clamp(cam1, 1, kMvMaxCameras);
}

inline int cameraIndex0From1(int cam1)
{
	return clampCameraIndex1(cam1) - 1;
}

inline std::string mvCameraSourceName(int cam0)
{
	const int idx = std::clamp(cam0, 0, kMvMaxCameras - 1);
	return "MultiReplay - MV Cam " + std::to_string(idx + 1);
}

// Exclude plugin-owned output sources from camera input pickers so an operator
// cannot accidentally feed a replay or MV output back into Branch Output.
inline bool isInternalOutputSourceId(const char *id)
{
	if (!id || !*id)
		return false;
	return std::strcmp(id, kReplayChannelSourceId) == 0 ||
	       std::strcmp(id, kMvCameraSourceId) == 0;
}

// Decide which canonical camera slots need an active ReplayChannel preview
// feed during review (!followLive).
//
// A slot needs a feed if it is configured AND either its dock multiview tile
// is visible OR an independent multireplay_mv_camera OBS source exists/is
// active for that slot. Following camera-dedup.hpp, only the canonical owner
// slot gets a feed; duplicate slots share their canonical owner's feed.
template <std::size_t N>
std::array<bool, N>
computeWantedFeeds(const std::array<bool, N> &configured,
		   const std::array<bool, N> &tileVisible,
		   const std::array<bool, N> &mvSourceActive,
		   const std::array<int, N> &canonical)
{
	std::array<bool, N> slotWanted{};
	for (std::size_t i = 0; i < N; i++)
		slotWanted[i] =
			configured[i] && (tileVisible[i] || mvSourceActive[i]);

	std::array<bool, N> feedWanted{};
	for (std::size_t i = 0; i < N; i++) {
		if (!slotWanted[i])
			continue;
		const int owner = canonical[i];
		if (owner >= 0 && static_cast<std::size_t>(owner) < N &&
		    canonical[static_cast<std::size_t>(owner)] == owner) {
			feedWanted[static_cast<std::size_t>(owner)] = true;
		}
	}
	return feedWanted;
}

template <std::size_t N>
int countActiveFeeds(const std::array<bool, N> &feedWanted)
{
	int count = 0;
	for (bool w : feedWanted)
		if (w)
			count++;
	return count;
}

// Throttle live preview cues while dragging the SeekBar so dragging stays
// responsive without blocking the UI thread on rapid mousemove events.
struct DragScrubThrottle {
	static constexpr int64_t kDefaultIntervalNs = 90'000'000LL; // 90 ms

	int64_t intervalNs = kDefaultIntervalNs;
	int64_t lastEmitNs = 0;
	int64_t lastTargetNs = kNoInstant;
	bool hasEmitted = false;

	void reset()
	{
		lastEmitNs = 0;
		lastTargetNs = kNoInstant;
		hasEmitted = false;
	}

	bool shouldEmit(int64_t nowNs, int64_t targetMasterNs)
	{
		if (targetMasterNs == kNoInstant)
			return false;
		if (hasEmitted) {
			if (targetMasterNs == lastTargetNs)
				return false;
			if (nowNs - lastEmitNs < intervalNs)
				return false;
		}
		hasEmitted = true;
		lastEmitNs = nowNs;
		lastTargetNs = targetMasterNs;
		return true;
	}
};

// Keep a non-zero fallback resolution for multireplay_mv_camera sources so OBS
// scene item bounding boxes never collapse to 0x0 during live/replay switches
// or when a target source is temporarily unavailable.
struct CachedDimensions {
	uint32_t width = 1920;
	uint32_t height = 1080;

	void seed(uint32_t w, uint32_t h)
	{
		if (w > 0 && h > 0) {
			width = w;
			height = h;
		}
	}

	std::pair<uint32_t, uint32_t> resolve(uint32_t targetW,
					      uint32_t targetH)
	{
		if (targetW > 0 && targetH > 0) {
			width = targetW;
			height = targetH;
		}
		return {width, height};
	}
};

} // namespace multireplay
