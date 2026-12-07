// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2025 Jibril Sharafi

#include <atomic>
#include <sys/time.h>
#include "esp_sntp.h"
#include "esp_timer.h"

#include "customtime.h"
#include "customnet.h"
#include "duration_format.h"
#include "time_floor.h"
#include "unix_time.h"

#if __has_include("git_rev.h")
#include "git_rev.h"
#endif
#ifndef GIT_COMMIT_UNIX_TIME
#define GIT_COMMIT_UNIX_TIME 0ULL
#endif

namespace CustomTime {
    // Use the explicitly configured local NTP server. This is a numeric IPv4 address, so
    // synchronisation does not need DNS or any Internet host lookup.
    static constexpr char NTP_SERVER[] = "192.168.1.11";

    static std::atomic<bool> _begun{false};
    static std::atomic<bool> _clockWasValid{false};
    static std::atomic<bool> _syncAttemptInProgress{false};
    static uint64_t _lastSyncAttempt = 0;

    // Time floor state (see TimeFloor). Written from the sntp_sync_time override on the lwIP
    // tcpip thread, where NVS and the logger are off limits, so it hands its work over to task
    // context (_handleRejectedAnswer, persistPendingFloor) through these atomics. The floor
    // starts at the build floor so an answer landing before begin() is already guarded.
    static std::atomic<uint32_t> _floorSeconds{static_cast<uint32_t>(GIT_COMMIT_UNIX_TIME)};
    static std::atomic<uint32_t> _anchorSeconds{static_cast<uint32_t>(GIT_COMMIT_UNIX_TIME)};
    static std::atomic<uint32_t> _pendingFloorPersist{0};
    static std::atomic<uint32_t> _rejectedCandidate{0};
    static std::atomic<bool> _rejectionPending{false};
    static std::atomic<uint32_t> _lastRejectionWarningSeconds{0};
    static volatile bool _resyncRequested = false;

    static uint32_t _uptimeSeconds() {
        return static_cast<uint32_t>(esp_timer_get_time() / 1000000LL);
    }

    static bool _isClockValid();
    static void _checkAndSyncTime();

    static void _persistFloor(uint32_t floorSeconds) {
        Preferences preferences;
        if (!preferences.begin(PREFERENCES_NAMESPACE_TIME, false)) {
            LOG_ERROR("Failed to open preferences namespace: %s", PREFERENCES_NAMESPACE_TIME);
            return;
        }
        if (preferences.putUInt(TIME_FLOOR_KEY, floorSeconds) == 0) {
            LOG_ERROR("Failed to persist the time floor %llu", (uint64_t)floorSeconds);
        }
        preferences.end();
    }

    static uint32_t _loadPersistedFloor() {
        Preferences preferences;
        if (!preferences.begin(PREFERENCES_NAMESPACE_TIME, true)) return 0;
        uint32_t floorSeconds = preferences.getUInt(TIME_FLOOR_KEY, 0);
        preferences.end();
        return floorSeconds;
    }

    static void _configureNtpServer() {
        // A single, fixed local server; no public fallback servers or hostname resolution.
        configTime(0, 0, NTP_SERVER);
    }

    bool begin() {
        uint32_t persistedFloor = _loadPersistedFloor();
        uint32_t bootFloor = TimeFloor::effective(GIT_COMMIT_UNIX_TIME, persistedFloor);
        _floorSeconds.store(bootFloor);
        _anchorSeconds.store(bootFloor);
        LOG_DEBUG("Time floor %llu (build %llu, persisted %llu)",
                  (uint64_t)bootFloor, (uint64_t)GIT_COMMIT_UNIX_TIME, (uint64_t)persistedFloor);

        // configTime only starts asynchronous SNTP; do not block boot waiting for an
        // NTP response. The web UI and local services remain available when the server
        // is absent or unreachable.
        _configureNtpServer();
        _lastSyncAttempt = millis64();
        _begun.store(true);
        return isTimeSynched();
    }

    // Derived from the clock on every call. Both clock setters (sntp_sync_time, setUnixTime)
    // keep it in the valid range, so once valid it stays valid. False before begin(): the
    // clock kept across a soft reset is valid too, and the tasks started before begin() would
    // otherwise trust it before NTP has even been configured.
    bool isTimeSynched() {
        if (!_begun.load()) return false;
        _checkAndSyncTime();

        bool valid = _isClockValid();
        if (valid && !_clockWasValid.exchange(true)) LOG_INFO("Time synchronized");
        return valid;
    }

    bool isNowCloseToHour(uint64_t toleranceMillis) {
        uint64_t millisFromHour = UnixTime::millisFromNearestUtcHour(getUnixTimeMilliseconds());
        char toleranceHuman[DURATION_FORMAT_BUFFER_SIZE], fromHourHuman[DURATION_FORMAT_BUFFER_SIZE];
        DurationFormat::humanizeDuration(toleranceMillis, toleranceHuman, sizeof(toleranceHuman));
        DurationFormat::humanizeDuration(millisFromHour, fromHourHuman, sizeof(fromHourHuman));
        if (millisFromHour <= toleranceMillis) {
            LOG_DEBUG("Current time is %s from the nearest UTC hour (within %s)", fromHourHuman, toleranceHuman);
            return true;
        }
        LOG_DEBUG("Current time is not close to any UTC hour (%s away)", fromHourHuman);
        return false;
    }

    // True when the nearest UTC hour (the one the hourly save is stamped with) is 00
    bool isNowHourZero() {
        return UnixTime::nearestUtcHourSeconds(getUnixTime()) % 86400ULL == 0;
    }

    uint64_t getUnixTime() {
        struct timeval tv;
        gettimeofday(&tv, NULL);
        return (uint64_t)(tv.tv_sec);
    }

    uint64_t getUnixTimeMilliseconds() {
        struct timeval tv;
        gettimeofday(&tv, NULL);
        return tv.tv_sec * 1000LL + (tv.tv_usec / 1000LL);
    }

    void getTimestamp(char* buffer, size_t bufferSize) {
        struct timeval tv;
        gettimeofday(&tv, NULL);
        struct tm timeinfo;
        localtime_r(&tv.tv_sec, &timeinfo);
        strftime(buffer, bufferSize, TIMESTAMP_FORMAT, &timeinfo);
    }

    void getTimestampIso(char* buffer, size_t bufferSize) {
        struct timeval tv;
        gettimeofday(&tv, NULL);
        struct tm utc_tm;
        gmtime_r(&tv.tv_sec, &utc_tm);
        int32_t milliseconds = tv.tv_usec / 1000;
        snprintf(buffer, bufferSize, TIMESTAMP_ISO_FORMAT,
                 utc_tm.tm_year + 1900, utc_tm.tm_mon + 1, utc_tm.tm_mday,
                 utc_tm.tm_hour, utc_tm.tm_min, utc_tm.tm_sec, milliseconds);
    }

    void getTimestampIsoRoundedToHour(char* buffer, size_t bufferSize) {
        time_t rounded = (time_t)UnixTime::nearestUtcHourSeconds(getUnixTime());
        struct tm utc_tm;
        gmtime_r(&rounded, &utc_tm);
        snprintf(buffer, bufferSize, TIMESTAMP_ISO_FORMAT,
                 utc_tm.tm_year + 1900, utc_tm.tm_mon + 1, utc_tm.tm_mday,
                 utc_tm.tm_hour, utc_tm.tm_min, utc_tm.tm_sec, uint32_t(0));
    }

    void getDateIsoOfNearestHour(char* buffer, size_t bufferSize, int offsetDays) {
        time_t rounded = (time_t)UnixTime::nearestUtcHourSeconds(getUnixTime()) + (time_t)offsetDays * 86400;
        struct tm utc_tm;
        gmtime_r(&rounded, &utc_tm);
        snprintf(buffer, bufferSize, DATE_ISO_FORMAT, utc_tm.tm_year + 1900, utc_tm.tm_mon + 1, utc_tm.tm_mday);
    }

    void timestampFromUnix(time_t unixSeconds, char* buffer, size_t bufferSize) {
        struct tm timeinfo;
        localtime_r(&unixSeconds, &timeinfo);
        strftime(buffer, bufferSize, TIMESTAMP_FORMAT, &timeinfo);
    }

    void timestampIsoFromUnix(time_t unixSeconds, char* buffer, size_t bufferSize) {
        struct tm utc_tm;
        gmtime_r(&unixSeconds, &utc_tm);
        snprintf(buffer, bufferSize, TIMESTAMP_ISO_FORMAT,
                 utc_tm.tm_year + 1900, utc_tm.tm_mon + 1, utc_tm.tm_mday,
                 utc_tm.tm_hour, utc_tm.tm_min, utc_tm.tm_sec, 0);
    }

    void getDate(char* buffer, size_t bufferSize) {
        struct timeval tv;
        gettimeofday(&tv, NULL);
        struct tm timeinfo;
        localtime_r(&tv.tv_sec, &timeinfo);
        strftime(buffer, bufferSize, DATE_FORMAT, &timeinfo);
    }

    void getCurrentDateIso(char* buffer, size_t bufferSize) {
        struct timeval tv;
        gettimeofday(&tv, NULL);
        struct tm utc_tm;
        gmtime_r(&tv.tv_sec, &utc_tm);
        snprintf(buffer, bufferSize, DATE_ISO_FORMAT,
                 utc_tm.tm_year + 1900, utc_tm.tm_mon + 1, utc_tm.tm_mday);
    }

    void getDateIsoOffset(char *outBuf, size_t outBufLen, int offsetDays) {
        time_t now;
        time(&now);
        now += (time_t)offsetDays * 86400;
        struct tm tm;
        gmtime_r(&now, &tm);
        snprintf(outBuf, outBufLen, DATE_ISO_FORMAT, tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday);
    }

    uint64_t getMillisecondsUntilNextHour() {
        return UnixTime::millisUntilNextUtcHour(getUnixTimeMilliseconds());
    }

    bool isUnixTimeValid(uint64_t unixTime, bool isMilliseconds) {
        return UnixTime::isValid(unixTime, isMilliseconds);
    }

    bool setUnixTime(uint64_t unixSeconds) {
        if (!isUnixTimeValid(unixSeconds, false)) {
            LOG_WARNING("Invalid Unix time provided: %llu", unixSeconds);
            return false;
        }

        // Lower-only (TimeFloor::onManualSet). Clear a queued sync persist first so it cannot land
        // in NVS after this one. A persist already in flight still can, but it is capped at the
        // ceiling, so at worst it undoes a voluntary lowering of a correct floor.
        _pendingFloorPersist.store(0);
        TimeFloor::ManualOutcome outcome =
            TimeFloor::onManualSet(_floorSeconds.load(), _anchorSeconds.load(), _uptimeSeconds(), unixSeconds);
        _anchorSeconds.store(outcome.anchor);
        _floorSeconds.store(outcome.floor);
        _persistFloor(outcome.floor);

        struct timeval tv;
        tv.tv_sec = (time_t)unixSeconds;
        tv.tv_usec = 0;
        if (settimeofday(&tv, NULL) != 0) {
            LOG_ERROR("Failed to set system time");
            return false;
        }

        LOG_INFO("Time manually synchronized: %llu (time floor %llu)", unixSeconds, (uint64_t)outcome.floor);
        return true;
    }

    void requestResync() {
        _resyncRequested = true;
    }

    void persistPendingFloor() {
        uint32_t pendingFloor = _pendingFloorPersist.exchange(0);
        if (pendingFloor != 0) _persistFloor(pendingFloor);
    }

    static void _handleRejectedAnswer() {
        if (!_rejectionPending.exchange(false)) return;

        uint64_t candidate = _rejectedCandidate.load();
        uint64_t floorSeconds = _floorSeconds.load();
        uint32_t nowSeconds = _uptimeSeconds();
        uint32_t lastWarning = _lastRejectionWarningSeconds.load();
        if (lastWarning == 0 || nowSeconds - lastWarning >= TIME_SYNC_INTERVAL / 1000) {
            _lastRejectionWarningSeconds.store(nowSeconds);
            if (TimeFloor::isZeroTransmitArtifact(candidate)) {
                LOG_WARNING("Rejected NTP time %llu: zero transmit timestamp (unsynchronized server). Keeping the current clock", candidate);
            } else if (!isUnixTimeValid(candidate, false)) {
                LOG_WARNING("Rejected NTP time %llu: outside the valid range. Keeping the current clock", candidate);
            } else {
                LOG_WARNING("Rejected NTP time %llu: more than %d s before the time floor %llu. Keeping the current clock",
                            candidate, TIME_FLOOR_TOLERANCE_SECONDS, floorSeconds);
            }
        } else {
            LOG_DEBUG("Rejected NTP time %llu (time floor %llu)", candidate, floorSeconds);
        }
        // Keep using the explicitly configured local server. A rejected answer is retried
        // at the normal schedule; it must never trigger public NTP fallback traffic.
    }

    static bool _isClockValid() {
        time_t now;
        time(&now);
        return isUnixTimeValid((uint64_t)now, false);
    }

    // Never waits: this runs on caller tasks, including async_tcp. configTime() only kicks
    // SNTP; the answer lands asynchronously in sntp_sync_time(). Only local link readiness
    // is required; absence of Internet or DNS cannot block the UI or trigger a restart.
    static void _checkAndSyncTime() {
        bool idle = false;
        if (!_syncAttemptInProgress.compare_exchange_strong(idle, true)) return;

        _handleRejectedAnswer();
        uint64_t currentTime = millis64();
        bool isTimeToSync = (currentTime - _lastSyncAttempt >= (uint64_t)TIME_SYNC_INTERVAL);
        bool needToRetry = !_isClockValid() &&
                           (currentTime - _lastSyncAttempt >= (uint64_t)TIME_SYNC_RETRY_IF_NOT_SYNCHED);
        if (!isTimeToSync && !needToRetry && !_resyncRequested) {
            _syncAttemptInProgress.store(false);
            return;
        }

        if (CustomNet::isFullyConnected(false)) {
            _resyncRequested = false;
            _lastSyncAttempt = currentTime;
            _configureNtpServer();
            if (!_isClockValid()) LOG_DEBUG("Local time sync requested, waiting for NTP answer from %s", NTP_SERVER);
        } else {
            LOG_DEBUG("Skipping local time sync - no network link");
        }
        _syncAttemptInProgress.store(false);
    }
};

// Runs on the lwIP tcpip thread: atomics only, no NVS or logger.
extern "C" void sntp_sync_time(struct timeval *tv) {
    uint64_t candidate = (uint64_t)tv->tv_sec;
    uint32_t floorSeconds = CustomTime::_floorSeconds.load();
    TimeFloor::AnswerOutcome outcome =
        TimeFloor::onAnswer(floorSeconds, CustomTime::_anchorSeconds.load(), CustomTime::_uptimeSeconds(), candidate,
                            TIME_FLOOR_TOLERANCE_SECONDS);
    if (!outcome.accept) {
        CustomTime::_rejectedCandidate.store(static_cast<uint32_t>(candidate));
        CustomTime::_rejectionPending.store(true);
        return;
    }

    sntp_sync_mode_t mode = sntp_get_sync_mode();
    if (mode == SNTP_SYNC_MODE_IMMED) {
        settimeofday(tv, NULL);
        sntp_set_sync_status(SNTP_SYNC_STATUS_COMPLETED);
    } else if (mode == SNTP_SYNC_MODE_SMOOTH) {
        struct timeval now;
        gettimeofday(&now, NULL);
        int64_t cpuTime = (int64_t)now.tv_sec * 1000000LL + (int64_t)now.tv_usec;
        int64_t sntpTime = (int64_t)tv->tv_sec * 1000000LL + (int64_t)tv->tv_usec;
        int64_t delta = sntpTime - cpuTime;
        struct timeval tvDelta;
        tvDelta.tv_sec = (time_t)(delta / 1000000LL);
        tvDelta.tv_usec = (suseconds_t)(delta % 1000000LL);
        if (adjtime(&tvDelta, NULL) == -1) {
            settimeofday(tv, NULL);
            sntp_set_sync_status(SNTP_SYNC_STATUS_COMPLETED);
        } else {
            sntp_set_sync_status(SNTP_SYNC_STATUS_IN_PROGRESS);
        }
    }

    if (outcome.floor != floorSeconds) {
        CustomTime::_floorSeconds.store(outcome.floor);
        CustomTime::_pendingFloorPersist.store(outcome.floor);
    }
}
