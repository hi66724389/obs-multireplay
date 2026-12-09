/*
obs-multireplay — broadcast-style instant replay for OBS Studio
Copyright (C) 2026 obs-multireplay contributors
SPDX-License-Identifier: GPL-2.0-or-later

Pure world-timecode (wall-clock) conversion and formatting.

Header-only and free of OBS/Qt types so every timezone, DST, reboot-negative
masterNs, and boundary case can be unit-tested standalone without OBS.
*/

#pragma once

#include "session-clock.hpp"

#include <climits>
#include <cstdio>
#include <cstdint>
#include <cstdlib>
#include <ctime>
#include <string>

namespace multireplay {

enum class WorldTimeMode : int {
	Local = 0, // system local timezone, e.g. 16:05:12.56 (UTC+8)
	Utc = 1,   // coordinated universal time, e.g. 08:05:12.56 UTC
	Dual = 2,  // local + UTC side by side
	Off = 3,   // disabled (relative timecode only)
};

inline constexpr int kWorldTimeModeMin = static_cast<int>(WorldTimeMode::Local);
inline constexpr int kWorldTimeModeMax = static_cast<int>(WorldTimeMode::Off);

inline WorldTimeMode worldTimeModeFromInt(int mode)
{
	if (mode < kWorldTimeModeMin || mode > kWorldTimeModeMax)
		return WorldTimeMode::Local;
	return static_cast<WorldTimeMode>(mode);
}

namespace world_time_detail {

// Howard Hinnant's civil calendar algorithms: exact Gregorian conversion between
// days since 1970-01-01 and (year, month, day), independent of OS CRT limits.
struct CivilDateTime {
	int year = 1970;
	int month = 1;
	int day = 1;
	int hour = 0;
	int minute = 0;
	int second = 0;
};

inline int64_t daysFromCivil(int64_t y, unsigned m, unsigned d)
{
	y -= m <= 2 ? 1 : 0;
	const int64_t era = (y >= 0 ? y : y - 399) / 400;
	const unsigned yoe = static_cast<unsigned>(y - era * 400);
	const unsigned doy =
		(153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
	const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
	return era * 146097 + static_cast<int64_t>(doe) - 719468;
}

inline CivilDateTime civilFromUnixSeconds(int64_t unixSec)
{
	constexpr int64_t kSecPerDay = 86400;
	int64_t days = unixSec / kSecPerDay;
	int64_t rem = unixSec % kSecPerDay;
	if (rem < 0) {
		rem += kSecPerDay;
		days -= 1;
	}

	const int64_t z = days + 719468;
	const int64_t era = (z >= 0 ? z : z - 146096) / 146097;
	const unsigned doe = static_cast<unsigned>(z - era * 146097);
	const unsigned yoe =
		(doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
	int64_t y = static_cast<int64_t>(yoe) + era * 400;
	const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
	const unsigned mp = (5 * doy + 2) / 153;
	const unsigned d = doy - (153 * mp + 2) / 5 + 1;
	const unsigned m = mp < 10 ? mp + 3 : mp - 9;
	y += (m <= 2) ? 1 : 0;

	CivilDateTime out;
	out.year = static_cast<int>(y);
	out.month = static_cast<int>(m);
	out.day = static_cast<int>(d);
	out.hour = static_cast<int>(rem / 3600);
	out.minute = static_cast<int>((rem % 3600) / 60);
	out.second = static_cast<int>(rem % 60);
	return out;
}

inline bool safeMasterToValidWallNs(const SessionEpoch &epoch, int64_t masterNs,
				    int64_t &wallNsOut)
{
	if (masterNs == kNoInstant || epoch.wallNs <= 0)
		return false;

	// Guard against signed int64_t overflow in (masterNs - epoch.masterNs).
	if ((epoch.masterNs < 0 && masterNs > INT64_MAX + epoch.masterNs) ||
	    (epoch.masterNs > 0 && masterNs < INT64_MIN + epoch.masterNs))
		return false;
	const int64_t delta = masterNs - epoch.masterNs;

	if ((delta > 0 && epoch.wallNs > INT64_MAX - delta) ||
	    (delta < 0 && epoch.wallNs < INT64_MIN - delta))
		return false;

	const int64_t wallNs = masterToWallNs(epoch, masterNs);
	if (wallNs <= 0)
		return false;

	// Upper bound: year 9999-12-31T23:59:59Z (253402300799 s).
	constexpr int64_t kMaxUnixSec = 253402300799LL;
	if (wallNs / 1'000'000'000LL > kMaxUnixSec)
		return false;

	wallNsOut = wallNs;
	return true;
}

inline int localUtcOffsetMinutesAt(int64_t unixSec)
{
	// Windows CRT _localtime64_s rejects timestamps past year 3000.
	constexpr int64_t kMaxCrtSec = 32535215999LL;
	if (unixSec <= 0 || unixSec > kMaxCrtSec)
		return 0;

	const std::time_t t = static_cast<std::time_t>(unixSec);
	std::tm loc{};
	std::tm utc{};
#ifdef _WIN32
	if (localtime_s(&loc, &t) != 0 || gmtime_s(&utc, &t) != 0)
		return 0;
#else
	if (!localtime_r(&t, &loc) || !gmtime_r(&t, &utc))
		return 0;
#endif
	const int64_t locDays = daysFromCivil(
		static_cast<int64_t>(loc.tm_year) + 1900,
		static_cast<unsigned>(loc.tm_mon + 1),
		static_cast<unsigned>(loc.tm_mday));
	const int64_t utcDays = daysFromCivil(
		static_cast<int64_t>(utc.tm_year) + 1900,
		static_cast<unsigned>(utc.tm_mon + 1),
		static_cast<unsigned>(utc.tm_mday));
	const int64_t locSec = locDays * 86400 + loc.tm_hour * 3600 +
			       loc.tm_min * 60 + loc.tm_sec;
	const int64_t utcSec = utcDays * 86400 + utc.tm_hour * 3600 +
			       utc.tm_min * 60 + utc.tm_sec;
	return static_cast<int>((locSec - utcSec) / 60);
}

} // namespace world_time_detail

// Format a UTC offset in minutes:
//   +480  -> "UTC+8"
//   -300  -> "UTC-5"
//      0  -> "UTC+0"
//   +330  -> "UTC+05:30"
//   -210  -> "UTC-03:30"
inline std::string formatUtcOffset(int offsetMinutes)
{
	const char sign = offsetMinutes < 0 ? '-' : '+';
	const int absMin = offsetMinutes < 0 ? -offsetMinutes : offsetMinutes;
	const int h = absMin / 60;
	const int m = absMin % 60;
	char buf[32];
	if (m == 0)
		std::snprintf(buf, sizeof(buf), "UTC%c%d", sign, h);
	else
		std::snprintf(buf, sizeof(buf), "UTC%c%02d:%02d", sign, h, m);
	return std::string(buf);
}

// Convert masterNs to valid positive Unix wall-clock nanoseconds, or return
// false if masterNs is kNoInstant, epoch is unseated, or the result is <= 0.
inline bool tryMasterToWallNs(const SessionEpoch &epoch, int64_t masterNs,
			      int64_t &wallNsOut)
{
	return world_time_detail::safeMasterToValidWallNs(epoch, masterNs,
							  wallNsOut);
}

// Format world time for the SeekBar overlay (centisecond precision):
//   Local -> "16:05:12.56 (UTC+8)"
//   Utc   -> "08:05:12.56 UTC"
//   Dual  -> "16:05:12.56 (UTC+8) / 08:05:12.56 UTC"
//   Off   -> ""
inline std::string formatWorldTimeOverlayWithOffset(const SessionEpoch &epoch,
						    int64_t masterNs,
						    WorldTimeMode mode,
						    int localOffsetMinutes)
{
	if (mode == WorldTimeMode::Off)
		return {};
	int64_t wallNs = 0;
	if (!tryMasterToWallNs(epoch, masterNs, wallNs))
		return {};

	const int64_t unixSec = wallNs / 1'000'000'000LL;
	const int cs = static_cast<int>((wallNs % 1'000'000'000LL) / 10'000'000LL);

	const auto fmtHmsCs = [cs](const world_time_detail::CivilDateTime &dt) {
		char buf[32];
		std::snprintf(buf, sizeof(buf), "%02d:%02d:%02d.%02d", dt.hour,
			      dt.minute, dt.second, cs);
		return std::string(buf);
	};

	const auto localDt = world_time_detail::civilFromUnixSeconds(
		unixSec + static_cast<int64_t>(localOffsetMinutes) * 60);
	const auto utcDt = world_time_detail::civilFromUnixSeconds(unixSec);

	switch (mode) {
	case WorldTimeMode::Local:
		return fmtHmsCs(localDt) + " (" +
		       formatUtcOffset(localOffsetMinutes) + ")";
	case WorldTimeMode::Utc:
		return fmtHmsCs(utcDt) + " UTC";
	case WorldTimeMode::Dual:
		return fmtHmsCs(localDt) + " (" +
		       formatUtcOffset(localOffsetMinutes) + ") / " +
		       fmtHmsCs(utcDt) + " UTC";
	case WorldTimeMode::Off:
	default:
		return {};
	}
}

inline std::string formatWorldTimeOverlay(const SessionEpoch &epoch,
					  int64_t masterNs, WorldTimeMode mode)
{
	if (mode == WorldTimeMode::Off)
		return {};
	int64_t wallNs = 0;
	if (!tryMasterToWallNs(epoch, masterNs, wallNs))
		return {};
	const int offsetMin = world_time_detail::localUtcOffsetMinutesAt(
		wallNs / 1'000'000'000LL);
	return formatWorldTimeOverlayWithOffset(epoch, masterNs, mode,
						offsetMin);
}

// Compact world time for event table In/Out cells (second precision):
//   Local -> "16:05:12"
//   Utc   -> "08:05:12Z"
//   Dual  -> "16:05:12 / 08:05:12Z"
//   Off   -> ""
inline std::string formatWorldTimeCompactWithOffset(const SessionEpoch &epoch,
						    int64_t masterNs,
						    WorldTimeMode mode,
						    int localOffsetMinutes)
{
	if (mode == WorldTimeMode::Off)
		return {};
	int64_t wallNs = 0;
	if (!tryMasterToWallNs(epoch, masterNs, wallNs))
		return {};

	const int64_t unixSec = wallNs / 1'000'000'000LL;
	const auto fmtHms = [](const world_time_detail::CivilDateTime &dt) {
		char buf[16];
		std::snprintf(buf, sizeof(buf), "%02d:%02d:%02d", dt.hour,
			      dt.minute, dt.second);
		return std::string(buf);
	};

	const auto localDt = world_time_detail::civilFromUnixSeconds(
		unixSec + static_cast<int64_t>(localOffsetMinutes) * 60);
	const auto utcDt = world_time_detail::civilFromUnixSeconds(unixSec);

	switch (mode) {
	case WorldTimeMode::Local:
		return fmtHms(localDt);
	case WorldTimeMode::Utc:
		return fmtHms(utcDt) + "Z";
	case WorldTimeMode::Dual:
		return fmtHms(localDt) + " / " + fmtHms(utcDt) + "Z";
	case WorldTimeMode::Off:
	default:
		return {};
	}
}

inline std::string formatWorldTimeCompact(const SessionEpoch &epoch,
					  int64_t masterNs, WorldTimeMode mode)
{
	if (mode == WorldTimeMode::Off)
		return {};
	int64_t wallNs = 0;
	if (!tryMasterToWallNs(epoch, masterNs, wallNs))
		return {};
	const int offsetMin = world_time_detail::localUtcOffsetMinutesAt(
		wallNs / 1'000'000'000LL);
	return formatWorldTimeCompactWithOffset(epoch, masterNs, mode,
						offsetMin);
}

// Full date + millisecond tooltip showing both Local and UTC:
//   "2026-12-09 16:05:12.560 (UTC+8)\n2026-12-09 08:05:12.560 UTC"
inline std::string formatWorldTimeTooltipWithOffset(const SessionEpoch &epoch,
						    int64_t masterNs,
						    int localOffsetMinutes)
{
	int64_t wallNs = 0;
	if (!tryMasterToWallNs(epoch, masterNs, wallNs))
		return {};

	const int64_t unixSec = wallNs / 1'000'000'000LL;
	const int ms = static_cast<int>((wallNs % 1'000'000'000LL) / 1'000'000LL);

	const auto fmtFull = [ms](const world_time_detail::CivilDateTime &dt) {
		char buf[40];
		std::snprintf(buf, sizeof(buf), "%04d-%02d-%02d %02d:%02d:%02d.%03d",
			      dt.year, dt.month, dt.day, dt.hour, dt.minute,
			      dt.second, ms);
		return std::string(buf);
	};

	const auto localDt = world_time_detail::civilFromUnixSeconds(
		unixSec + static_cast<int64_t>(localOffsetMinutes) * 60);
	const auto utcDt = world_time_detail::civilFromUnixSeconds(unixSec);

	return fmtFull(localDt) + " (" + formatUtcOffset(localOffsetMinutes) +
	       ")\n" + fmtFull(utcDt) + " UTC";
}

inline std::string formatWorldTimeTooltip(const SessionEpoch &epoch,
					  int64_t masterNs)
{
	int64_t wallNs = 0;
	if (!tryMasterToWallNs(epoch, masterNs, wallNs))
		return {};
	const int offsetMin = world_time_detail::localUtcOffsetMinutesAt(
		wallNs / 1'000'000'000LL);
	return formatWorldTimeTooltipWithOffset(epoch, masterNs, offsetMin);
}

} // namespace multireplay
