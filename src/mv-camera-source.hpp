/*
obs-multireplay — broadcast-style instant replay for OBS Studio
Copyright (C) 2026 obs-multireplay contributors
SPDX-License-Identifier: GPL-2.0-or-later

Independent OBS input source ("multireplay_mv_camera") exposing each Multiview
camera slot (Cam 1..8) as a standard video-only OBS source.

Follows the exact live/review state of the MultiReplay dock:
  - Follow-live: forwards the live camera source GPU texture with zero delay.
  - Review / Scrub / Replay: outputs the synchronised decoded ReplayChannel
    preview feed at the shared masterNs timeline instant.

Thread safety:
  - All obs_get_source_by_name() lookups and source creation happen strictly on
    the UI thread (poll() / frontend events).
  - The OBS graphics thread (video_render / get_width / get_height) only takes
    a brief pointer mutex to copy + addref the already-published target pointer.
  - Old obs_source_t references are always released OUTSIDE any mutex to avoid
    UI <-> graphics thread deadlocks.
  - All managed and published references are dropped on
    OBS_FRONTEND_EVENT_SCENE_COLLECTION_CLEANUP and OBS_FRONTEND_EVENT_EXIT.
*/

#pragma once

#include <obs.h>

#include "mv-camera-logic.hpp"
#include "replay-core.hpp"

#include <array>
#include <atomic>
#include <mutex>

namespace multireplay {

class MvCameraManager {
public:
	static MvCameraManager &instance();

	// Register the "multireplay_mv_camera" OBS source type (once, from
	// obs_module_load).
	void load();
	void unload();

	// Track whether a scene collection is currently loaded and active.
	void setSceneCollectionReady(bool ready)
	{
		sceneCollectionReady_.store(ready);
	}
	bool sceneCollectionReady() const
	{
		return sceneCollectionReady_.load();
	}

	// Ensure named sources "MultiReplay - MV Cam 1..8" exist for every
	// configured camera slot (UI thread only).
	void ensureSourcesForConfig(const Config &cfg);
	// Same, safe to call from any thread (runs inline on UI thread or queues
	// a UI task if sceneCollectionReady() is true).
	void ensureSourcesForConfigAsync(const Config &cfg);

	// Publish the resolved render target (live camera or preview feed) for
	// `cam0` (0..7). Takes ownership of `targetOwnedRef` (may be null) and
	// releases the previous target outside the lock. UI thread only.
	void setPublishedTarget(int cam0, obs_source_t *targetOwnedRef);

	// Acquire an add-ref'd reference to the currently published target for
	// `cam0`, or nullptr if none. Caller must obs_source_release().
	// Safe on the OBS graphics thread (tiny pointer mutex only).
	obs_source_t *acquirePublishedTarget(int cam0) const;

	// Drop all published render target refs (called on dock teardown and
	// scene collection cleanup/exit).
	void clearPublishedTargets();

	// Drop BOTH published render targets AND managed named source refs.
	// Must be called on OBS_FRONTEND_EVENT_SCENE_COLLECTION_CLEANUP and
	// OBS_FRONTEND_EVENT_EXIT before OBS clears scene data.
	void releaseAllSources();

	// True if any multireplay_mv_camera OBS source instance exists (or is
	// showing) for `cam0` (0..7). Lock-free.
	bool hasActiveSource(int cam0) const;
	std::array<bool, kMaxCameras> activeSourceMask() const;

	// Diagnostic counters for leak verification.
	int heldTargetRefs() const;
	int heldManagedRefs() const;

	// Internal hooks called by the OBS source callbacks.
	void onInstanceCreated(int cam0);
	void onInstanceDestroyed(int cam0, bool wasShowing);
	void onInstanceCameraChanged(int oldCam0, int newCam0, bool isShowing);
	void onInstanceShown(int cam0);
	void onInstanceHidden(int cam0);

private:
	MvCameraManager() = default;
	MvCameraManager(const MvCameraManager &) = delete;
	MvCameraManager &operator=(const MvCameraManager &) = delete;

	std::atomic<bool> sceneCollectionReady_{false};

	mutable std::mutex targetMutex_;
	std::array<obs_source_t *, kMaxCameras> publishedTargets_{};

	mutable std::mutex managedMutex_;
	std::array<obs_source_t *, kMaxCameras> managedSources_{};

	std::array<std::atomic<int>, kMaxCameras> instanceCount_{};
	std::array<std::atomic<int>, kMaxCameras> showingCount_{};
};

} // namespace multireplay
