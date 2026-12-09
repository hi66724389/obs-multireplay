/*
obs-multireplay — unit tests for world-timecode.hpp.
SPDX-License-Identifier: GPL-2.0-or-later

Standalone: no OBS or Qt dependencies. Exercises Local / UTC / Dual / Off
formatting, whole-hour and fractional-hour UTC offsets, negative masterNs from
projects reopened after a reboot, date rollovers across timezone offsets, and
boundary rejection (kNoInstant, unseated epoch, non-positive Unix wall time).
*/

#include "world-timecode.hpp"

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

static void test_utc_offset_formatting()
{
	CHECK(formatUtcOffset(480) == "UTC+8");
	CHECK(formatUtcOffset(-300) == "UTC-5");
	CHECK(formatUtcOffset(0) == "UTC+0");
	CHECK(formatUtcOffset(330) == "UTC+05:30");
	CHECK(formatUtcOffset(-210) == "UTC-03:30");
	CHECK(formatUtcOffset(345) == "UTC+05:45");
}

static void test_mode_clamping()
{
	CHECK(worldTimeModeFromInt(0) == WorldTimeMode::Local);
	CHECK(worldTimeModeFromInt(1) == WorldTimeMode::Utc);
	CHECK(worldTimeModeFromInt(2) == WorldTimeMode::Dual);
	CHECK(worldTimeModeFromInt(3) == WorldTimeMode::Off);
	CHECK(worldTimeModeFromInt(-1) == WorldTimeMode::Local);
	CHECK(worldTimeModeFromInt(99) == WorldTimeMode::Local);
}

static void test_overlay_and_compact_all_modes()
{
	// 2026-12-09 08:05:12.560 UTC == 1796803512.560 s since Unix epoch.
	const int64_t days = world_time_detail::daysFromCivil(2026, 12, 9);
	const int64_t baseSec = days * 86400 + 8 * 3600 + 5 * 60 + 12;
	const int64_t wallNs = baseSec * 1'000'000'000LL + 560'000'000LL;

	const SessionEpoch epoch{100'000'000'000LL, wallNs};
	const int64_t masterNs = 100'000'000'000LL;

	// Taiwan UTC+8 (+480 min): 16:05:12.56
	CHECK(formatWorldTimeOverlayWithOffset(epoch, masterNs,
					       WorldTimeMode::Local, 480) ==
	      "16:05:12.56 (UTC+8)");
	CHECK(formatWorldTimeOverlayWithOffset(epoch, masterNs,
					       WorldTimeMode::Utc, 480) ==
	      "08:05:12.56 UTC");
	CHECK(formatWorldTimeOverlayWithOffset(epoch, masterNs,
					       WorldTimeMode::Dual, 480) ==
	      "16:05:12.56 (UTC+8) / 08:05:12.56 UTC");
	CHECK(formatWorldTimeOverlayWithOffset(epoch, masterNs,
					       WorldTimeMode::Off, 480)
		      .empty());

	// Half-hour timezone UTC+05:30 (+330 min): 13:35:12.56
	CHECK(formatWorldTimeOverlayWithOffset(epoch, masterNs,
					       WorldTimeMode::Local, 330) ==
	      "13:35:12.56 (UTC+05:30)");

	// Compact table cell formatting
	CHECK(formatWorldTimeCompactWithOffset(epoch, masterNs,
					       WorldTimeMode::Local, 480) ==
	      "16:05:12");
	CHECK(formatWorldTimeCompactWithOffset(epoch, masterNs,
					       WorldTimeMode::Utc, 480) ==
	      "08:05:12Z");
	CHECK(formatWorldTimeCompactWithOffset(epoch, masterNs,
					       WorldTimeMode::Dual, 480) ==
	      "16:05:12 / 08:05:12Z");
	CHECK(formatWorldTimeCompactWithOffset(epoch, masterNs,
					       WorldTimeMode::Off, 480)
		      .empty());

	// Full millisecond tooltip
	CHECK(formatWorldTimeTooltipWithOffset(epoch, masterNs, 480) ==
	      "2026-12-09 16:05:12.560 (UTC+8)\n2026-12-09 08:05:12.560 UTC");
}

static void test_negative_master_ns_after_reboot()
{
	// Machine booted 10 seconds ago (epoch.masterNs = 10 s), and we reopened
	// a project recorded yesterday: masterNs is NEGATIVE (-86390 s), while
	// masterToWallNs(epoch, masterNs) is still a valid positive Unix time.
	const int64_t todayDays = world_time_detail::daysFromCivil(2026, 12, 9);
	const int64_t todaySec = todayDays * 86400 + 12 * 3600; // 12:00:00 UTC
	const SessionEpoch epoch{10'000'000'000LL, todaySec * 1'000'000'000LL};

	// 24 hours earlier than epoch => masterNs = 10s - 86400s = -86390s (negative!)
	const int64_t yesterdayMasterNs =
		10'000'000'000LL - 86400LL * 1'000'000'000LL + 250'000'000LL;
	CHECK(yesterdayMasterNs < 0);

	int64_t wallOut = 0;
	CHECK(tryMasterToWallNs(epoch, yesterdayMasterNs, wallOut));
	CHECK(wallOut > 0);

	CHECK(formatWorldTimeOverlayWithOffset(epoch, yesterdayMasterNs,
					       WorldTimeMode::Utc, 480) ==
	      "12:00:00.25 UTC");
	CHECK(formatWorldTimeOverlayWithOffset(epoch, yesterdayMasterNs,
					       WorldTimeMode::Local, 480) ==
	      "20:00:00.25 (UTC+8)");
	CHECK(formatWorldTimeTooltipWithOffset(epoch, yesterdayMasterNs, 480) ==
	      "2026-12-08 20:00:00.250 (UTC+8)\n2026-12-08 12:00:00.250 UTC");
}

static void test_date_rollover_across_timezone()
{
	// 2026-12-31 20:30:00.000 UTC -> 2027-01-01 04:30:00.000 (UTC+8)
	const int64_t days = world_time_detail::daysFromCivil(2026, 12, 31);
	const int64_t sec = days * 86400 + 20 * 3600 + 30 * 60;
	const SessionEpoch epoch{0, sec * 1'000'000'000LL};

	CHECK(formatWorldTimeTooltipWithOffset(epoch, 0, 480) ==
	      "2027-01-01 04:30:00.000 (UTC+8)\n2026-12-31 20:30:00.000 UTC");
	// Negative offset UTC-5 -> 2026-12-31 15:30:00.000
	CHECK(formatWorldTimeTooltipWithOffset(epoch, 0, -300) ==
	      "2026-12-31 15:30:00.000 (UTC-5)\n2026-12-31 20:30:00.000 UTC");
}

static void test_invalid_boundaries_return_empty()
{
	const int64_t validWall =
		world_time_detail::daysFromCivil(2026, 12, 9) * 86400LL *
		1'000'000'000LL;
	const SessionEpoch validEpoch{1000, validWall};
	const SessionEpoch unseatedEpoch{0, 0};

	// kNoInstant
	CHECK(formatWorldTimeOverlayWithOffset(validEpoch, kNoInstant,
					       WorldTimeMode::Local, 480)
		      .empty());
	CHECK(formatWorldTimeCompactWithOffset(validEpoch, kNoInstant,
					       WorldTimeMode::Utc, 0)
		      .empty());
	CHECK(formatWorldTimeTooltipWithOffset(validEpoch, kNoInstant, 480)
		      .empty());

	// Unseated epoch {0, 0}
	CHECK(formatWorldTimeOverlayWithOffset(unseatedEpoch, 5'000'000'000LL,
					       WorldTimeMode::Local, 480)
		      .empty());
	CHECK(formatWorldTimeCompactWithOffset(unseatedEpoch, 5'000'000'000LL,
					       WorldTimeMode::Dual, 480)
		      .empty());
	CHECK(formatWorldTimeTooltipWithOffset(unseatedEpoch, 5'000'000'000LL,
					       480)
		      .empty());

	// Resulting Unix time <= 0 (before 1970-01-01)
	const SessionEpoch tinyEpoch{5'000'000'000LL, 1'000'000'000LL};
	CHECK(formatWorldTimeOverlayWithOffset(tinyEpoch, 0,
					       WorldTimeMode::Utc, 0)
		      .empty());
	CHECK(formatWorldTimeOverlayWithOffset(tinyEpoch, 4'000'000'000LL,
					       WorldTimeMode::Utc, 0)
		      .empty());
}

int main()
{
	test_utc_offset_formatting();
	test_mode_clamping();
	test_overlay_and_compact_all_modes();
	test_negative_master_ns_after_reboot();
	test_date_rollover_across_timezone();
	test_invalid_boundaries_return_empty();

	if (g_fail) {
		std::printf("%d check(s) FAILED\n", g_fail);
		return 1;
	}
	std::printf("world_timecode: all checks passed\n");
	return 0;
}
