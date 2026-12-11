// Copyright 2017 The ChromiumOS Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "cfm-device-monitor/camera-monitor/tools.h"

#include <base/files/file_util.h>
#include <base/functional/function_ref.h>
#include <base/logging.h>
#include <base/posix/safe_strerror.h>
#include <base/strings/strcat.h>
#include <base/strings/string_number_conversions.h>
#include <base/threading/platform_thread.h>
#include <base/time/time.h>
#include <errno.h>
#include <unistd.h>

#include <string>
#include <string_view>

namespace huddly_monitor {

namespace {

const base::TimeDelta kHotplugSleepTime = base::Milliseconds(200);
// Kernel v6.6 caps /dev/kmsg records at PRINTK_MESSAGE_MAX (2048 bytes);
// 8192 bytes also covers legacy CONSOLE_EXT_LOG_MAX on older kernels so
// devkmsg_read() never fails with EINVAL and drops a record.
constexpr size_t kKmsgBufSize = 8192;
constexpr unsigned int kKmsgLevelMask = 0x7;

bool LookForErrorBlockingImpl(
    const std::string& error_key,
    const std::string& error_exception,
    base::FunctionRef<ssize_t(char*, size_t)> read_fn,
    std::string* err_msg) {
  char buffer[kKmsgBufSize];
  while (true) {
    ssize_t read_result = read_fn(buffer, sizeof(buffer));
    if (read_result < 0) {
      if (errno == EINTR) {
        continue;
      }
      if (errno == EPIPE) {
        // Ring buffer messages were overwritten; the kernel resets the read
        // position to the next valid record so we can continue reading.
        VLOG(1) << "Kernel log ring buffer overrun; continuing from next "
                   "available record.";
        continue;
      }
      *err_msg = base::StrCat(
          {"Reading kernel log failed: ", base::safe_strerror(errno)});
      return false;
    }
    if (read_result == 0) {
      return false;
    }

    std::string_view record(buffer, static_cast<size_t>(read_result));
    if (MatchKmsgRecord(record, kKmsgLogErr, error_key, error_exception)) {
      return true;
    }
  }
}

}  // namespace

void ConsumeAndDiscardInput(int fd) {
  // Always hold for kHotplugSleepTime (200ms) because HotplugDeviceGuado
  // relies on this sleep to keep USB VBUS powered off even if |fd| is invalid.
  base::PlatformThread::Sleep(kHotplugSleepTime);
  // /dev/kmsg implements lseek(0, SEEK_END) by jumping the reader's sequence
  // cursor to the next unread record, discarding all earlier messages without
  // having to read them out.
  if (fd >= 0 && lseek(fd, 0, SEEK_END) < 0) {
    PLOG(WARNING) << "Failed to seek kernel log to end";
  }
}

bool MatchKmsgRecord(std::string_view record,
                     int max_level,
                     std::string_view error_key,
                     std::string_view error_exception) {
  if (error_key.empty()) {
    return false;
  }
  // /dev/kmsg record format:
  //   <prio>,<seq>,<timestamp_us>,<flags>[,<caller>];<message>\n[ <dict>\n...]
  size_t comma = record.find(',');
  size_t semicolon = record.find(';');
  if (comma == std::string_view::npos || semicolon == std::string_view::npos ||
      comma > semicolon) {
    return false;
  }

  unsigned int prio = 0;
  if (!base::StringToUint(record.substr(0, comma), &prio)) {
    return false;
  }
  if (static_cast<int>(prio & kKmsgLevelMask) > max_level) {
    return false;
  }

  std::string_view message = record.substr(semicolon + 1);
  size_t newline = message.find('\n');
  if (newline != std::string_view::npos) {
    message = message.substr(0, newline);
  }

  if (message.find(error_key) == std::string_view::npos) {
    return false;
  }
  return error_exception.empty() ||
         message.find(error_exception) == std::string_view::npos;
}

bool LookForErrorBlockingForTesting(
    const std::string& error_key,
    const std::string& error_exception,
    base::FunctionRef<ssize_t(char*, size_t)> read_fn,
    std::string* err_msg) {
  return LookForErrorBlockingImpl(error_key, error_exception, read_fn, err_msg);
}

bool LookForErrorBlocking(const std::string& error_key,
                          const std::string& error_exception,
                          int fd,
                          std::string* err_msg) {
  if (fd < 0) {
    *err_msg = "Kernel log fd is invalid";
    return false;
  }

  return LookForErrorBlockingImpl(
      error_key, error_exception,
      [fd](char* buf, size_t len) -> ssize_t { return read(fd, buf, len); },
      err_msg);
}

uint32_t GetGpioNumGuado(uint8_t bus_num, uint8_t port_num) {
  const uint32_t kFrontLeft = 218;
  const uint32_t kFrontRight = 219;
  const uint32_t kBackDual = 209;
  if (bus_num == 1) {
    switch (port_num) {
      case 2:
        return kFrontLeft;
      case 3:
        return kFrontRight;
      case 5:
      case 6:
        return kBackDual;
      default:
        return 0;
    }
  }

  if (bus_num == 2) {
    switch (port_num) {
      case 1:
        return kFrontLeft;
      case 2:
        return kFrontRight;
      case 3:
      case 4:
        return kBackDual;
      default:
        return 0;
    }
  }

  return 0;
}

bool GetDevice(uint16_t vid, uint16_t pid, libusb_device **device,
               std::string *err_msg) {
  libusb_context *context;
  libusb_device **device_list;
  *device = nullptr;

  if (libusb_init(&context)) {  // On failure.
    *err_msg = "Failed to get context";
    return false;
  }

  int num_devices = 0;
  if ((num_devices = libusb_get_device_list(context, &device_list)) < 0) {
    *err_msg = "Failed to get USB devices";
    return false;
  }

  for (int i = 0; i < num_devices; i++) {
    libusb_device_descriptor descriptor;

    // If device descriptor can be acquired, and acquired
    // descriptor belongs to desired device, return true.
    if (!libusb_get_device_descriptor(device_list[i], &descriptor) &&
        vid == descriptor.idVendor && pid == descriptor.idProduct) {
      *device = device_list[i];
      libusb_ref_device(*device);
    }
  }

  libusb_free_device_list(device_list, 1);

  return *device != nullptr;
}

bool HotplugDeviceGuado(uint16_t vid, uint16_t pid, int klog_fd) {
  // Guado uses /sys/class/gpio/* to control VBUS power to the USB ports.
  libusb_device *huddly = nullptr;
  std::string err_msg = "";
  if (!GetDevice(vid, pid, &huddly, &err_msg)) {
    LOG(INFO) << "Failed to find camera. Cannot hotplug.";
    if (!err_msg.empty()) LOG(ERROR) << err_msg;
    return false;
  }
  uint8_t bus_num = libusb_get_bus_number(huddly);
  uint8_t port_num = libusb_get_port_number(huddly);
  uint32_t gpio_num = GetGpioNumGuado(bus_num, port_num);
  if (!gpio_num) {  // unknown gpio number.
    LOG(ERROR) << "Failed to get gpio number.";
    return false;
  }
  std::string gpio_string = std::to_string(gpio_num);

  // Set direction of byte flow in gpio.
  std::string out_string = "out";
  base::FilePath direction_path("/sys/class/gpio/gpio" + gpio_string +
                                "/direction");
  if (!base::WriteFile(direction_path, out_string)) {
    LOG(WARNING) << "Failed to set GPIO direction.";
    return false;
  }

  // Turn off power going to gpio.
  std::string toggle = "0";
  base::FilePath toggle_path("/sys/class/gpio/gpio" + gpio_string + "/value");
  if (!base::WriteFile(toggle_path, toggle)) {
    LOG(WARNING) << "Failed to cut GPIO power.";
    return false;
  }

  // Consume and discard all further input to avoid triggering restarts for
  // things that happened before the power down.
  ConsumeAndDiscardInput(klog_fd);

  // Bring back power going to gpio.
  toggle = "1";
  if (!base::WriteFile(toggle_path, toggle)) {
    LOG(WARNING) << "Failed to turn on GPIO.";
    return false;
  }

  return true;
}

}  // namespace huddly_monitor
