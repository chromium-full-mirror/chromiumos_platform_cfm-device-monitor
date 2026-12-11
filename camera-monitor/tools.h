// Copyright 2017 The ChromiumOS Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CAMERA_MONITOR_TOOLS_H_
#define CAMERA_MONITOR_TOOLS_H_

#include <base/functional/function_ref.h>
#include <libusb-1.0/libusb.h>
#include <stdint.h>
#include <stdlib.h>
#include <sys/types.h>

#include <string>
#include <string_view>

namespace huddly_monitor {

constexpr uint16_t kHuddlyVid = 0x2bd9;
constexpr uint16_t kHuddlyPid = 0x0011;
constexpr int kKmsgLogErr = 3;

// Sleeps for the 200ms hotplug window, then seeks the /dev/kmsg |fd| to
// SEEK_END so errors logged before or during a USB power cycle are skipped
// instead of re-triggering a reset. Always sleeps even when |fd| < 0 because
// HotplugDeviceGuado relies on the delay to hold USB VBUS off.
void ConsumeAndDiscardInput(int fd);

// Parses a /dev/kmsg record (<prio>,<seq>,<timestamp_us>,<flags>;<message>)
// and returns true if its syslog level is <= |max_level| and its message line
// contains |error_key| without containing |error_exception|.
bool MatchKmsgRecord(std::string_view record,
                     int max_level,
                     std::string_view error_key,
                     std::string_view error_exception);

// Same as LookForErrorBlocking, using a custom record-read callback for unit
// tests (e.g. simulating /dev/kmsg EPIPE ring-buffer overruns and EINTR).
bool LookForErrorBlockingForTesting(
    const std::string& error_key,
    const std::string& error_exception,
    base::FunctionRef<ssize_t(char*, size_t)> read_fn,
    std::string* err_msg);

// Reads /dev/kmsg records from |fd| and searches for |error_key| at syslog
// level <= kKmsgLogErr. Blocks until a match is found or on EOF / read error.
// If |error_exception| is non-empty, records matching |error_exception| are
// ignored.
bool LookForErrorBlocking(const std::string& error_key,
                          const std::string& error_exception,
                          int fd,
                          std::string* err_msg);

// Guado specific.
uint32_t GetGpioNumGuado(uint8_t bus_num, uint8_t port_num);

// Returns true and saves device pointer to *device.
// False and *device == nullptr on failure or device not found.
bool GetDevice(uint16_t vid, uint16_t pid,
               libusb_device **device,
               std::string *err_msg);

// TODO(felixe): Restructure the code to put the file reading logic outside the
// hotplug actuator.
// Hotplug device using GPIO and while the device is powered off, consume and
// discard any data on the kernel log fd in a non-blocking fashion.
bool HotplugDeviceGuado(uint16_t vid, uint16_t pid, int klog_fd);

}  // namespace huddly_monitor

#endif  // CAMERA_MONITOR_TOOLS_H_
