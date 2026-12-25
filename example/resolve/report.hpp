// Copyright (c) 2026 Peter Eisenlohr
// SPDX-License-Identifier: BSL-1.0

//
// What the programs print, and what a lookup comes back with. As config.hpp, this knows no event
// loop.
//
#pragma once

#include "config.hpp"

#include <c_ares_async/logging.hpp>
#include <c_ares_async/resolver.hpp>
#include <c_ares_async/types.hpp>

#include <spdlog/spdlog.h>

#include <cstddef>
#include <memory>
#include <optional>
#include <string_view>
#include <vector>

//
// The program, the library and anyhttp each log at a level of their own, so each gets a logger of
// its own -- all three on the same sink. anyhttp logs to spdlog's default logger, so that one is
// anyhttp's, the program has 'out' and the library 'library'. Without -v, there are the results
// and whatever went wrong, -v adds what the library and anyhttp have to say, -vv anyhttp's debug.
//
extern std::shared_ptr<spdlog::logger> out;

void setupLogging(const Config& config);

//
// The library does not log by itself, it only says what there is to log.
//
void logToSpdlog(c_ares_async::log_level level, std::string_view message);

//
// Says that the server 'name' of --server could not be looked up, unless that was cancelled.
//
void reportServerFailure(std::string_view name, const c_ares_async::error_code& ec);

// --------------------------------------------------------------------------------------------------

//
// What came back for one name. The resolver behind --native has no way to ask for the HTTPS
// record, so that half stays empty there.
//
struct Lookup
{
   c_ares_async::error_code ec;
   c_ares_async::resolver::results_type endpoints;
   c_ares_async::error_code httpsEc;
   c_ares_async::resolver::https_results_type records;

   //
   // Puts what c-ares came back with in order, once both halves are in.
   //
   void tidy();
};

//
// Prints what came back for config.hosts, each one the moment its answer is in -- or, with
// --ordered, in the order they were given.
//
class Report
{
public:
   explicit Report(const Config& config);

   //
   // Takes the answer for config.hosts[index].
   //
   void add(size_t index, Lookup lookup);

private:
   void print(size_t index, const Lookup& lookup) const;

   const Config& m_config;
   size_t m_width; // of the longest name

   //
   // Only with --ordered: the answers that are in but have to wait, because a name given before
   // theirs has none yet. One slow name holds up every row behind it this way, though none of the
   // lookups.
   //
   std::vector<std::optional<Lookup>> m_waiting;
   size_t m_reported = 0; // the first name that has not been printed yet
};
