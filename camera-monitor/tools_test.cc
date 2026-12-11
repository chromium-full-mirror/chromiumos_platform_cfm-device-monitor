// Copyright 2017 The ChromiumOS Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "cfm-device-monitor/camera-monitor/tools.h"

#include <base/files/file_path.h>
#include <base/files/file_util.h>
#include <base/files/scoped_file.h>
#include <base/files/scoped_temp_dir.h>
#include <base/strings/strcat.h>
#include <base/strings/string_number_conversions.h>
#include <base/time/time.h>
#include <brillo/test_helpers.h>
#include <errno.h>
#include <fcntl.h>
#include <gmock/gmock.h>
#include <gtest/gtest.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include <string>
#include <string_view>
#include <vector>

namespace {

using ::testing::HasSubstr;

constexpr char kTestErrorKey[] = "TOOLS_UNITTEST_ERROR";
constexpr char kTestErrorException[] = "TOOLS_UNITTEST_ERROR EXCEPT";
constexpr char kTestNotPresentException[] = "TOOLS_UNITTEST_ERROR foo";

// Syslog severity levels used in /dev/kmsg priority fields (bottom 3 bits).
constexpr int kLogEmerg = 0;
constexpr int kLogCrit = 2;
constexpr int kLogErr = 3;
constexpr int kLogWarn = 4;
constexpr int kLogInfo = 6;
constexpr int kLogDebug = 7;

// Formats a Linux /dev/kmsg record:
//   <prio>,<seq>,<timestamp_us>,<flags>;<message>\n[ <dict>\n]
std::string MakeKmsgRecord(int prio,
                           std::string_view message,
                           std::string_view dict = "") {
  std::string rec =
      base::StrCat({base::NumberToString(prio), ",10,1000,-;", message, "\n"});
  if (!dict.empty()) {
    base::StrAppend(&rec, {" ", dict, "\n"});
  }
  return rec;
}

// Creates a SOCK_SEQPACKET socketpair to emulate /dev/kmsg record boundaries,
// writes each record, closes the writer end so reads hit EOF after draining,
// and stores the reader fd in |reader|.
void MakeRecordStream(const std::vector<std::string>& records,
                      base::ScopedFD* reader) {
  int fds[2] = {-1, -1};
  ASSERT_EQ(socketpair(AF_UNIX, SOCK_SEQPACKET, 0, fds), 0);
  reader->reset(fds[0]);
  base::ScopedFD writer(fds[1]);
  for (const std::string& rec : records) {
    ASSERT_EQ(send(writer.get(), rec.data(), rec.size(), 0),
              static_cast<ssize_t>(rec.size()));
  }
}

class ToolTest : public ::testing::Test {};

TEST_F(ToolTest, TestGetGpioNumGuado) {
  // Values for bus 1.
  EXPECT_EQ(huddly_monitor::GetGpioNumGuado(1, 2), 218);
  EXPECT_EQ(huddly_monitor::GetGpioNumGuado(1, 3), 219);
  EXPECT_EQ(huddly_monitor::GetGpioNumGuado(1, 5), 209);
  EXPECT_EQ(huddly_monitor::GetGpioNumGuado(1, 6), 209);
  // Invalid value.
  EXPECT_EQ(huddly_monitor::GetGpioNumGuado(1, 1), 0);

  // Values for bus 2.
  EXPECT_EQ(huddly_monitor::GetGpioNumGuado(2, 1), 218);
  EXPECT_EQ(huddly_monitor::GetGpioNumGuado(2, 2), 219);
  EXPECT_EQ(huddly_monitor::GetGpioNumGuado(2, 3), 209);
  EXPECT_EQ(huddly_monitor::GetGpioNumGuado(2, 4), 209);

  // Invalid values.
  EXPECT_EQ(huddly_monitor::GetGpioNumGuado(2, 5), 0);
  EXPECT_EQ(huddly_monitor::GetGpioNumGuado(3, 2), 0);
}

TEST_F(ToolTest, TestMatchKmsgRecord) {
  // LOG_ERR (3) and more severe levels match, including non-zero facility.
  EXPECT_TRUE(huddly_monitor::MatchKmsgRecord(
      MakeKmsgRecord(kLogErr, kTestErrorKey), huddly_monitor::kKmsgLogErr,
      kTestErrorKey, ""));
  EXPECT_TRUE(huddly_monitor::MatchKmsgRecord(
      MakeKmsgRecord((1 << 3) | kLogErr, kTestErrorKey),
      huddly_monitor::kKmsgLogErr, kTestErrorKey, ""));
  EXPECT_TRUE(huddly_monitor::MatchKmsgRecord(
      MakeKmsgRecord(kLogCrit, kTestErrorKey), huddly_monitor::kKmsgLogErr,
      kTestErrorKey, ""));
  EXPECT_TRUE(huddly_monitor::MatchKmsgRecord(
      MakeKmsgRecord(kLogEmerg, kTestErrorKey), huddly_monitor::kKmsgLogErr,
      kTestErrorKey, ""));

  // Optional caller field before ';' is handled.
  EXPECT_TRUE(huddly_monitor::MatchKmsgRecord(
      "3,10,1000,-,caller=T12;TOOLS_UNITTEST_ERROR\n",
      huddly_monitor::kKmsgLogErr, kTestErrorKey, ""));

  // Levels above LOG_ERR (warn, info, debug) are ignored.
  EXPECT_FALSE(huddly_monitor::MatchKmsgRecord(
      MakeKmsgRecord(kLogWarn, kTestErrorKey), huddly_monitor::kKmsgLogErr,
      kTestErrorKey, ""));
  EXPECT_FALSE(huddly_monitor::MatchKmsgRecord(
      MakeKmsgRecord(kLogInfo, kTestErrorKey), huddly_monitor::kKmsgLogErr,
      kTestErrorKey, ""));
  EXPECT_FALSE(huddly_monitor::MatchKmsgRecord(
      MakeKmsgRecord(kLogDebug, kTestErrorKey), huddly_monitor::kKmsgLogErr,
      kTestErrorKey, ""));

  // Exception filtering.
  EXPECT_FALSE(huddly_monitor::MatchKmsgRecord(
      MakeKmsgRecord(kLogErr, kTestErrorException), huddly_monitor::kKmsgLogErr,
      kTestErrorKey, kTestErrorException));
  EXPECT_TRUE(huddly_monitor::MatchKmsgRecord(
      MakeKmsgRecord(kLogErr, kTestErrorException), huddly_monitor::kKmsgLogErr,
      kTestErrorKey, kTestNotPresentException));

  // Dictionary continuation lines are not matched.
  EXPECT_FALSE(huddly_monitor::MatchKmsgRecord(
      MakeKmsgRecord(kLogErr, "unrelated message",
                     "SUBSYSTEM=TOOLS_UNITTEST_ERROR"),
      huddly_monitor::kKmsgLogErr, kTestErrorKey, ""));

  // Empty error key and malformed records return false.
  EXPECT_FALSE(huddly_monitor::MatchKmsgRecord(
      MakeKmsgRecord(kLogErr, kTestErrorKey), huddly_monitor::kKmsgLogErr, "",
      ""));
  EXPECT_FALSE(huddly_monitor::MatchKmsgRecord("", huddly_monitor::kKmsgLogErr,
                                               kTestErrorKey, ""));
  EXPECT_FALSE(huddly_monitor::MatchKmsgRecord(
      "TOOLS_UNITTEST_ERROR", huddly_monitor::kKmsgLogErr, kTestErrorKey, ""));
  EXPECT_FALSE(huddly_monitor::MatchKmsgRecord(
      "3;10,1000,-;TOOLS_UNITTEST_ERROR\n", huddly_monitor::kKmsgLogErr,
      kTestErrorKey, ""));
  EXPECT_FALSE(huddly_monitor::MatchKmsgRecord(
      "bad,17,1007,-;TOOLS_UNITTEST_ERROR\n", huddly_monitor::kKmsgLogErr,
      kTestErrorKey, ""));
}

TEST_F(ToolTest, TestInvalidFd) {
  std::string err_msg;

  EXPECT_FALSE(huddly_monitor::LookForErrorBlocking(kTestErrorKey, "", -1,
                                                    &err_msg));
  EXPECT_THAT(err_msg, HasSubstr("invalid"));
}

TEST_F(ToolTest, TestReadErrorPopulatesErrMsg) {
  int fds[2] = {-1, -1};
  ASSERT_EQ(pipe(fds), 0);
  base::ScopedFD reader(fds[0]);
  base::ScopedFD writer(fds[1]);

  // Reading from the write end of a pipe fails with EBADF.
  std::string err_msg;
  EXPECT_FALSE(huddly_monitor::LookForErrorBlocking(
      kTestErrorKey, "", writer.get(), &err_msg));
  EXPECT_THAT(err_msg, HasSubstr("Reading kernel log failed"));
}

TEST_F(ToolTest, TestEpipeAndEintrRecovery) {
  int call_count = 0;
  std::string err_msg;
  std::string matching = MakeKmsgRecord(kLogErr, kTestErrorKey);

  bool found = huddly_monitor::LookForErrorBlockingForTesting(
      kTestErrorKey, "",
      [&](char* buf, size_t len) -> ssize_t {
        int call = call_count++;
        if (call == 0 || call == 1) {
          errno = (call == 0) ? EPIPE : EINTR;
          return -1;
        }
        if (matching.size() > len) {
          errno = EINVAL;
          return -1;
        }
        memcpy(buf, matching.data(), matching.size());
        return static_cast<ssize_t>(matching.size());
      },
      &err_msg);

  EXPECT_TRUE(found);
  EXPECT_EQ(call_count, 3);
  EXPECT_TRUE(err_msg.empty());
}

TEST_F(ToolTest, TestEmptyStream) {
  std::string err_msg;
  base::ScopedFD fd;
  ASSERT_NO_FATAL_FAILURE(MakeRecordStream({}, &fd));

  EXPECT_FALSE(huddly_monitor::LookForErrorBlocking(kTestErrorKey, "", fd.get(),
                                                    &err_msg));
  EXPECT_TRUE(err_msg.empty());
}

TEST_F(ToolTest, TestNonMatchingStream) {
  std::string err_msg;
  base::ScopedFD fd;
  ASSERT_NO_FATAL_FAILURE(MakeRecordStream(
      {
          MakeKmsgRecord(kLogInfo, kTestErrorKey),
          MakeKmsgRecord(kLogErr, "unrelated error"),
      },
      &fd));

  EXPECT_FALSE(huddly_monitor::LookForErrorBlocking(kTestErrorKey, "", fd.get(),
                                                    &err_msg));
  EXPECT_TRUE(err_msg.empty());
}

TEST_F(ToolTest, TestMatchingStream) {
  std::string err_msg;
  base::ScopedFD fd;
  ASSERT_NO_FATAL_FAILURE(MakeRecordStream(
      {
          MakeKmsgRecord(kLogInfo, "info line"),
          MakeKmsgRecord(kLogErr, "prefix TOOLS_UNITTEST_ERROR suffix",
                         "SUBSYSTEM=usb"),
      },
      &fd));

  EXPECT_TRUE(huddly_monitor::LookForErrorBlocking(kTestErrorKey, "", fd.get(),
                                                   &err_msg));
  EXPECT_TRUE(err_msg.empty());
}

TEST_F(ToolTest, TestExceptionMatching) {
  std::string err_msg;
  base::ScopedFD fd;
  ASSERT_NO_FATAL_FAILURE(MakeRecordStream(
      {
          MakeKmsgRecord(kLogErr, "TOOLS_UNITTEST_ERROR EXCEPT ignored"),
      },
      &fd));

  EXPECT_FALSE(huddly_monitor::LookForErrorBlocking(
      kTestErrorKey, kTestErrorException, fd.get(), &err_msg));
  EXPECT_TRUE(err_msg.empty());
}

TEST_F(ToolTest, TestExceptionNotMatching) {
  std::string err_msg;
  base::ScopedFD fd;
  ASSERT_NO_FATAL_FAILURE(MakeRecordStream(
      {
          MakeKmsgRecord(kLogErr, "TOOLS_UNITTEST_ERROR EXCEPT ignored"),
          MakeKmsgRecord(kLogErr, "TOOLS_UNITTEST_ERROR real failure"),
      },
      &fd));

  EXPECT_TRUE(huddly_monitor::LookForErrorBlocking(
      kTestErrorKey, kTestErrorException, fd.get(), &err_msg));
  EXPECT_TRUE(err_msg.empty());

  base::ScopedFD fd2;
  ASSERT_NO_FATAL_FAILURE(MakeRecordStream(
      {
          MakeKmsgRecord(kLogErr, kTestErrorException),
      },
      &fd2));
  EXPECT_TRUE(huddly_monitor::LookForErrorBlocking(
      kTestErrorKey, kTestNotPresentException, fd2.get(), &err_msg));
  EXPECT_TRUE(err_msg.empty());
}

TEST_F(ToolTest, TestConsumeAndDiscardInput) {
  base::ScopedTempDir temp_dir;
  ASSERT_TRUE(temp_dir.CreateUniqueTempDir());
  base::FilePath log_path = temp_dir.GetPath().Append("kmsg");
  ASSERT_TRUE(
      base::WriteFile(log_path, MakeKmsgRecord(kLogErr, kTestErrorKey)));

  base::ScopedFD fd(open(log_path.value().c_str(), O_RDONLY | O_CLOEXEC));
  ASSERT_TRUE(fd.is_valid());

  base::TimeTicks start = base::TimeTicks::Now();
  huddly_monitor::ConsumeAndDiscardInput(fd.get());
  EXPECT_GE(base::TimeTicks::Now() - start, base::Milliseconds(200));

  char buf[64];
  EXPECT_EQ(read(fd.get(), buf, sizeof(buf)), 0);

  // Records appended after draining are still read and matched.
  ASSERT_TRUE(
      base::AppendToFile(log_path, MakeKmsgRecord(kLogErr, kTestErrorKey)));
  std::string err_msg;
  EXPECT_TRUE(huddly_monitor::LookForErrorBlocking(kTestErrorKey, "", fd.get(),
                                                   &err_msg));
  EXPECT_TRUE(err_msg.empty());

  // Non-seekable fd (ESPIPE) and invalid fd still hold the 200ms sleep window.
  int pipe_fds[2] = {-1, -1};
  ASSERT_EQ(pipe(pipe_fds), 0);
  base::ScopedFD pipe_r(pipe_fds[0]);
  base::ScopedFD pipe_w(pipe_fds[1]);
  huddly_monitor::ConsumeAndDiscardInput(pipe_r.get());

  base::TimeTicks start_invalid = base::TimeTicks::Now();
  huddly_monitor::ConsumeAndDiscardInput(-1);
  EXPECT_GE(base::TimeTicks::Now() - start_invalid, base::Milliseconds(200));
}

}  // namespace

int main(int argc, char** argv) {
  SetUpTests(&argc, argv, true);
  return RUN_ALL_TESTS();
}
