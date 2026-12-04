// Copyright (c) 2026 Peter Eisenlohr
// SPDX-License-Identifier: BSL-1.0

//
// A TLS key log of a test's own, and what one has to have in it: the secrets of a TLS 1.3
// handshake, which is what the fake server speaks over TCP and all that QUIC speaks.
//
#pragma once

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <filesystem>
#include <format>
#include <fstream>
#include <set>
#include <sstream>
#include <string>
#include <system_error>
#include <vector>

#include <unistd.h>

//
// A file in the temporary directory, named after the test, that is gone again with this.
//
struct test_keylog
{
   test_keylog()
   {
      //
      // A parameterized test is named "Name/Parameter", which is no file name.
      //
      std::string name = testing::UnitTest::GetInstance()->current_test_info()->name();
      std::ranges::replace(name, '/', '_');
      path = std::filesystem::temp_directory_path() /
             std::format("c_ares_async_keylog_{}_{}", ::getpid(), name);
   }

   ~test_keylog()
   {
      std::error_code ignored;
      std::filesystem::remove(path, ignored);
   }

   test_keylog(const test_keylog&) = delete;
   test_keylog& operator=(const test_keylog&) = delete;

   //
   // The lines, each split into its fields: label, client random and secret.
   //
   std::vector<std::vector<std::string>> lines() const
   {
      std::vector<std::vector<std::string>> lines;
      std::ifstream in(path);
      for (std::string line; std::getline(in, line);)
      {
         std::istringstream fields(line);
         auto& split = lines.emplace_back();
         for (std::string field; fields >> field;)
            split.push_back(field);
      }
      return lines;
   }

   //
   // What Wireshark needs for the traffic of one TLS 1.3 handshake: the four secrets, with the
   // same client random, from 'first' on -- before that, there may be what was in the file.
   //
   void expect_one_tls13_handshake(std::size_t first = 0) const
   {
      using testing::Contains;

      const auto logged = lines();
      ASSERT_GT(logged.size(), first) << "nothing in the key log";

      std::set<std::string> labels, randoms;
      for (std::size_t i = first; i < logged.size(); ++i)
      {
         const auto& line = logged[i];
         ASSERT_EQ(line.size(), 3u) << "label, client random, secret";
         labels.insert(line[0]);
         randoms.insert(line[1]);
         EXPECT_EQ(line[1].size(), 64u) << "32 bytes in hex";
      }

      EXPECT_THAT(labels, Contains("CLIENT_HANDSHAKE_TRAFFIC_SECRET"));
      EXPECT_THAT(labels, Contains("SERVER_HANDSHAKE_TRAFFIC_SECRET"));
      EXPECT_THAT(labels, Contains("CLIENT_TRAFFIC_SECRET_0"));
      EXPECT_THAT(labels, Contains("SERVER_TRAFFIC_SECRET_0"));
      EXPECT_EQ(randoms.size(), 1u) << "one handshake";
   }

   //
   // Whoever can read it can read the traffic.
   //
   void expect_only_the_owner_can_read_it() const
   {
      using perms = std::filesystem::perms;
      EXPECT_EQ(std::filesystem::status(path).permissions() & perms::all,
                perms::owner_read | perms::owner_write);
   }

   std::filesystem::path path;
};
