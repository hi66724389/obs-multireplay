/*
obs-multireplay — unit tests for mv-camera-logic.hpp.
SPDX-License-Identifier: GPL-2.0-or-later

Standalone: no OBS or Qt dependencies. Verifies MV camera source naming and
clamping, internal output source exclusion, deduplicated preview feed demand
when Dock Monitors are hidden, drag-scrub throttling, and non-zero fallback
dimensions.
*/

#include "camera-dedup.hpp"
#include "mv-camera-logic.hpp"

#include <cstdio>
#include <string>

using namespace multireplay;

static int g_fail = 0;

#define CHECK(cond)                                                         \
	do {                                                                \
		if (!(cond)) {                                              \
			std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, \
				    #cond);                                 \
			++g_fail;                                           \
		}                                                           \
	} while (0)

static void test_naming_and_clamping()
{
	CHECK(mvCameraSourceName(0) == "MultiReplay - MV Cam 1");
	CHECK(mvCameraSourceName(7) == "MultiReplay - MV Cam 8");
	CHECK(mvCameraSourceName(-3) == "MultiReplay - MV Cam 1");
	CHECK(mvCameraSourceName(99) == "MultiReplay - MV Cam 8");

	CHECK(clampCameraIndex1(0) == 1);
	CHECK(clampCameraIndex1(1) == 1);
	CHECK(clampCameraIndex1(8) == 8);
	CHECK(clampCameraIndex1(42) == 8);

	CHECK(cameraIndex0From1(1) == 0);
	CHECK(cameraIndex0From1(8) == 7);
	CHECK(cameraIndex0From1(-5) == 0);
	CHECK(cameraIndex0From1(100) == 7);
}

static void test_internal_output_source_exclusion()
{
	CHECK(isInternalOutputSourceId("multireplay_channel"));
	CHECK(isInternalOutputSourceId("multireplay_mv_camera"));
	CHECK(!isInternalOutputSourceId("dshow_input"));
	CHECK(!isInternalOutputSourceId("ffmpeg_source"));
	CHECK(!isInternalOutputSourceId(""));
	CHECK(!isInternalOutputSourceId(nullptr));
}

static void test_wanted_feeds_with_hidden_dock_monitors()
{
	std::array<std::string, 8> names{"CamA", "CamB", "CamA", "",
					 "",     "",     "",     ""};
	std::array<bool, 8> configured{true,  true,  true,  false,
				       false, false, false, false};
	// Dock Monitors / showMultiview are completely OFF: no dock tile visible.
	std::array<bool, 8> tileVisible{};
	// Only slot 2 (duplicate of slot 0 "CamA") has an active MV Cam source.
	std::array<bool, 8> mvActive{false, false, true,  false,
				     false, false, false, false};

	const auto canonical = canonicalCameraIndices(names);
	const auto feeds =
		computeWantedFeeds(configured, tileVisible, mvActive, canonical);

	// Canonical owner 0 gets the single shared feed; duplicate slot 2 does NOT
	// spawn a second decoder; slot 1 has neither visible tile nor MV source.
	CHECK(feeds[0] == true);
	CHECK(feeds[1] == false);
	CHECK(feeds[2] == false);
	CHECK(countActiveFeeds(feeds) == 1);
}

static void test_wanted_feeds_ignores_unconfigured_mv_source()
{
	std::array<std::string, 8> names{"CamA", "", "", "", "", "", "", ""};
	std::array<bool, 8> configured{true,  false, false, false,
				       false, false, false, false};
	std::array<bool, 8> tileVisible{};
	// User manually placed an MV Cam source pointing at unconfigured slot 4.
	std::array<bool, 8> mvActive{false, false, false, false,
				     true,  false, false, false};

	const auto canonical = canonicalCameraIndices(names);
	const auto feeds =
		computeWantedFeeds(configured, tileVisible, mvActive, canonical);
	CHECK(countActiveFeeds(feeds) == 0);
}

static void test_wanted_feeds_combines_dock_tiles_and_mv_sources()
{
	std::array<std::string, 8> names{"CamA", "CamB", "CamC", "",
					 "",     "",     "",     ""};
	std::array<bool, 8> configured{true,  true,  true,  false,
				       false, false, false, false};
	std::array<bool, 8> tileVisible{true,  false, false, false,
					false, false, false, false};
	std::array<bool, 8> mvActive{false, true,  true,  false,
				     false, false, false, false};

	const auto canonical = canonicalCameraIndices(names);
	const auto feeds =
		computeWantedFeeds(configured, tileVisible, mvActive, canonical);
	CHECK(feeds[0] == true);
	CHECK(feeds[1] == true);
	CHECK(feeds[2] == true);
	CHECK(countActiveFeeds(feeds) == 3);
}

static void test_drag_scrub_throttle()
{
	DragScrubThrottle throttle;
	throttle.intervalNs = 90'000'000LL; // 90 ms

	// Invalid instant is always rejected.
	CHECK(!throttle.shouldEmit(1'000'000'000LL, kNoInstant));

	// First valid drag emits immediately.
	CHECK(throttle.shouldEmit(1'000'000'000LL, 50'000'000'000LL));

	// Move within 90 ms window is suppressed.
	CHECK(!throttle.shouldEmit(1'050'000'000LL, 51'000'000'000LL));

	// Same target even after 90 ms is suppressed.
	CHECK(!throttle.shouldEmit(1'200'000'000LL, 50'000'000'000LL));

	// New target at >= 90 ms emits.
	CHECK(throttle.shouldEmit(1'090'000'000LL, 52'000'000'000LL));

	// Reset allows immediate emit again.
	throttle.reset();
	CHECK(throttle.shouldEmit(1'100'000'000LL, 52'000'000'000LL));
}

static void test_cached_dimensions_never_collapse_to_zero()
{
	CachedDimensions dims;
	CHECK(dims.width == 1920 && dims.height == 1080);

	// Zero seed is ignored.
	dims.seed(0, 0);
	CHECK(dims.width == 1920 && dims.height == 1080);

	// Valid canvas seed updates fallback.
	dims.seed(1280, 720);
	auto r = dims.resolve(0, 0);
	CHECK(r.first == 1280 && r.second == 720);

	// Live target dimensions update cache.
	r = dims.resolve(2560, 1440);
	CHECK(r.first == 2560 && r.second == 1440);

	// Transient 0x0 during source switch keeps last valid dimensions.
	r = dims.resolve(0, 0);
	CHECK(r.first == 2560 && r.second == 1440);
	r = dims.resolve(1920, 0);
	CHECK(r.first == 2560 && r.second == 1440);
}

int main()
{
	test_naming_and_clamping();
	test_internal_output_source_exclusion();
	test_wanted_feeds_with_hidden_dock_monitors();
	test_wanted_feeds_ignores_unconfigured_mv_source();
	test_wanted_feeds_combines_dock_tiles_and_mv_sources();
	test_drag_scrub_throttle();
	test_cached_dimensions_never_collapse_to_zero();

	if (g_fail) {
		std::printf("%d check(s) FAILED\n", g_fail);
		return 1;
	}
	std::printf("mv_camera_logic: all checks passed\n");
	return 0;
}
