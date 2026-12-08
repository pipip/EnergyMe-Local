// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2025 Jibril Sharafi

#pragma once

#include <AdvancedLogger.h>
#include <Arduino.h>
#include <Preferences.h>

#include "constants.h"
#include "utils.h"
#include "unix_time.h"

// NTP servers are derived at runtime from the local network only (default gateway and
// DHCP-provided DNS server, see CustomTime::_configureNtpServers); no public servers.

#define TIME_SYNC_INTERVAL (60 * 60 * 1000)
#define TIME_SYNC_RETRY_IF_NOT_SYNCHED (60 * 1000)

// PREFERENCES_NAMESPACE_TIME: the persisted time floor (see TimeFloor)
#define TIME_FLOOR_KEY "floor_s"

#define TIMESTAMP_FORMAT "%Y-%m-%d %H:%M:%S"
#define TIMESTAMP_ISO_FORMAT "%04d-%02d-%02dT%02d:%02d:%02d.%03ldZ" // ISO 8601 format with milliseconds
#define DATE_FORMAT "%Y-%m-%d"
#define DATE_ISO_FORMAT "%04d-%02d-%02d"

namespace CustomTime {
    bool begin();
    // No need to stop anything here since once it executes at the beginning, there is no other use for this

    // This function is called frequently from other functions, ensuring that we check and sync time if needed
    bool isTimeSynched();
    bool isNowCloseToHour(uint64_t toleranceMillis = 60000);
    bool isNowHourZero();

    uint64_t getUnixTime();
    uint64_t getUnixTimeMilliseconds();
    void getTimestampIso(char* buffer, size_t bufferSize);
    void getTimestampIsoRoundedToHour(char* buffer, size_t bufferSize);
    void getCurrentDateIso(char* buffer, size_t bufferSize);
    void getDateIsoOffset(char *outBuf, size_t outBufLen, int offsetDays);
    // UTC date of the nearest hour (+ offsetDays): the date an hourly save belongs to
    void getDateIsoOfNearestHour(char* buffer, size_t bufferSize, int offsetDays = 0);

    uint64_t getMillisecondsUntilNextHour();

    void timestampIsoFromUnix(time_t unix, char* buffer, size_t bufferSize);

    bool isUnixTimeValid(uint64_t unixTime, bool isMilliseconds = true);

    // Manual time sync for devices without internet connectivity. Only lowers the time floor
    // (TimeFloor::onManualSet); the build floor still applies after a reboot.
    bool setUnixTime(uint64_t unixSeconds);

    // Forces the next sync check to run immediately. Called on interface failover:
    // the gateway-derived NTP server belongs to the old interface until then.
    void requestResync();

    // Writes a floor raised by NTP to NVS. Not done in isTimeSynched(), whose callers include
    // tasks with no stack budgeted for an NVS write: call it only from a task that already
    // writes Preferences at least as deep (the energy save task, so the persisted floor trails
    // by up to its interval, which only makes it more conservative).
    void persistPendingFloor();
}