// Copyright (c) 2026 Peter Eisenlohr
// SPDX-License-Identifier: BSL-1.0

#include "report.hpp"

#include <c_ares_async/error.hpp>

#include <spdlog/sinks/stdout_color_sinks.h>

#include <ares.h>

#include <algorithm>
#include <cstdio>
#include <format>
#include <print>
#include <ranges>
#include <string>
#include <utility>

#include <unistd.h>

static bool useColor = false;

std::shared_ptr<spdlog::logger> out;
static std::shared_ptr<spdlog::logger> library;

void setupLogging(const Config& config)
{
   useColor = config.color || isatty(STDOUT_FILENO);

   //
   // spdlog makes up its own mind about the terminal, so it has to be told as well.
   //
   auto sink = std::make_shared<spdlog::sinks::stdout_color_sink_mt>(
      config.color ? spdlog::color_mode::always : spdlog::color_mode::automatic);

   out = std::make_shared<spdlog::logger>("resolve", sink);
   library = std::make_shared<spdlog::logger>("c-ares-async", sink);
   auto anyhttp = std::make_shared<spdlog::logger>("anyhttp", sink);

   out->set_level(config.verbosity > 0 ? spdlog::level::debug : spdlog::level::info);
   library->set_level(config.verbosity > 0 ? spdlog::level::debug : spdlog::level::warn);
   anyhttp->set_level(config.verbosity > 1   ? spdlog::level::debug
                      : config.verbosity > 0 ? spdlog::level::info
                                             : spdlog::level::warn);

   spdlog::set_default_logger(anyhttp);
   spdlog::set_pattern("%H:%M:%S.%e %^%l%$ %v"); // the sink's, and with it all three loggers'
}

//
// Addresses come in the colours "ip -color address" gives them: IPv4 in magenta, IPv6 in blue.
// Host names are yellow, and what a DoH server says in the body of an error is orange. Only a
// terminal gets any of it unless --color says otherwise, which is where spdlog colours the log
// level as well.
//
enum class Color
{
   name,
   v6,
   v4,
   body
};

static std::string_view sgr(Color color)
{
   switch (color)
   {
   case Color::name:
      return "33";
   case Color::v6:
      return "34";
   case Color::v4:
      return "35";
   case Color::body:
      return "38;5;208"; // orange, of the 256 colours
   }
   return "0";
}

static std::string colored(std::string_view text, Color color)
{
   return useColor ? std::format("\x1b[{}m{}\x1b[0m", sgr(color), text) : std::string(text);
}

//
// An address, or an endpoint with one -- "9.9.9.9:853", "[2620:fe::fe]:853" -- in the colour of
// its family. Only the address is: the brackets and the port stay as they are, and so does
// anything that is no address at all. The text is kept as it is rather than written anew, which
// could tell the address differently.
//
static std::string coloredAddress(std::string_view word)
{
   std::string_view address = word;
   if (word.starts_with('['))
   {
      const auto close = word.find(']');
      if (close == std::string_view::npos)
         return std::string(word);
      address = word.substr(1, close - 1);
   }
   else if (std::ranges::count(word, ':') == 1)
      address = word.substr(0, word.find(':'));

   const auto parsed = makeAddress(address);
   if (!parsed)
      return std::string(word);

   const auto begin = address.data() - word.data();
   return std::format("{}{}{}", word.substr(0, begin),
                      colored(address, parsed->is_v4() ? Color::v4 : Color::v6),
                      word.substr(begin + address.size()));
}

//
// Each address in 'text' -- a server it talks to, the list of them it was given -- and the name
// a certificate is checked against, as in "established with [2620:fe::fe]:853, verified for
// 'dns.quad9.net'". The separators in between stay uncoloured.
//
static std::string coloredWords(std::string_view text)
{
   static constexpr std::string_view verified = "verified for '";
   if (const auto at = text.find(verified); at != std::string_view::npos)
   {
      const auto begin = at + verified.size();
      const auto end = text.find('\'', begin);
      if (end != std::string_view::npos && end > begin)
         return std::format("{}{}{}", coloredWords(text.substr(0, begin)),
                            colored(text.substr(begin, end - begin), Color::name),
                            coloredWords(text.substr(end)));
   }

   static constexpr std::string_view separators = " ,;()'\"";
   std::string result;
   while (!text.empty())
   {
      const auto end = std::min(text.find_first_of(separators), text.size());
      result += coloredAddress(text.substr(0, end));
      const auto next = std::min(text.find_first_not_of(separators, end), text.size());
      result += text.substr(end, next - end);
      text.remove_prefix(next);
   }
   return result;
}

//
// The library does not colour its messages, it may well write to a file. Here, the addresses in
// them are, and the body of a DoH error -- 'the server answers a query with status 505: "...",
// giving up on ...' -- is: what is between the quote after the status and the last one, the body
// may have its own. What the server says is left as it is otherwise.
//
static std::string coloredMessage(std::string_view message)
{
   if (!useColor)
      return std::string(message);

   static constexpr std::string_view status = "answers a query with status ";
   const auto at = message.find(status);
   if (at == std::string_view::npos)
      return coloredWords(message);

   const auto open = message.find(": \"", at + status.size());
   const auto close = message.rfind('"');
   if (open == std::string_view::npos || close <= open + 2)
      return coloredWords(message);

   const auto begin = open + 3;
   return std::format("{}{}{}", coloredWords(message.substr(0, begin)),
                      colored(message.substr(begin, close - begin), Color::body),
                      coloredWords(message.substr(close)));
}

void logToSpdlog(c_ares_async::log_level level, std::string_view message)
{
   switch (level)
   {
   case c_ares_async::log_level::debug:
      return library->debug("{}", coloredMessage(message));
   case c_ares_async::log_level::info:
      return library->info("{}", coloredMessage(message));
   case c_ares_async::log_level::warning:
      return library->warn("{}", coloredMessage(message));
   case c_ares_async::log_level::error:
      return library->error("{}", coloredMessage(message));
   }
}

void reportServerFailure(std::string_view name, const c_ares_async::error_code& ec)
{
   if (ec != c_ares_async::errors::canceled)
      out->error("--server {}: {}", name,
                 ec ? ec.message() : c_ares_async::make_ares_error(ARES_ENODATA).message());
}

// --------------------------------------------------------------------------------------------------

void Lookup::tidy()
{
   //
   // A name that cannot be encoded as a DNS name at all is no question for any record type, and
   // c-ares turns that one down locally, without a query. But where ares_getaddrinfo() says
   // ARES_EBADNAME, ares_search_dnsrec() says ARES_ENOMEM (c-ares 1.34.5), so the address error
   // is the one to believe and repeating it as a memory problem would only mislead.
   //
   if (ec == c_ares_async::make_ares_error(ARES_EBADNAME))
      httpsEc = {};

   //
   // The records of a set come in no particular order, and not in the same one twice. By priority
   // is the order a client goes through them in, and it puts the alias form first.
   //
   std::ranges::stable_sort(records, {}, &c_ares_async::https_record::priority);
}

//
// A name without an HTTPS record is the common case rather than a problem.
//
static bool isNoRecord(const c_ares_async::error_code& ec)
{
   return ec == c_ares_async::make_ares_error(ARES_ENODATA) ||
          ec == c_ares_async::make_ares_error(ARES_ENOTFOUND);
}

//
// Padded to 'width' before the colour goes on, as the escape sequences would count towards it.
//
static std::string toText(const c_ares_async::IpAddress& address, size_t width = 0)
{
   return colored(std::format("{:{}}", address.to_string(), width),
                  address.is_v4() ? Color::v4 : Color::v6);
}

static std::string toText(const c_ares_async::https_record& record)
{
   //
   // An empty target is the record's own name, which is a bare dot in presentation form.
   //
   std::string text = std::format(
      "{} {}", record.priority, record.target.empty() ? "." : colored(record.target, Color::name));
   for (std::string_view param : record.params)
   {
      //
      // The address hints are addresses like any other, the rest of the parameters are not. A
      // hint is a list of them, and the commas in between are no part of any.
      //
      const bool v4 = param.starts_with("ipv4hint=");
      const auto value = v4 || param.starts_with("ipv6hint=") ? param.find('=') + 1 : param.size();

      text += ' ';
      text += param.substr(0, value);
      bool first = true;
      if (value < param.size())
         for (const auto address : std::views::split(param.substr(value), ','))
         {
            text += std::exchange(first, false) ? "" : ",";
            text += colored(std::string_view(address), v4 ? Color::v4 : Color::v6);
         }
   }

   return text;
}

//
// Everything there is to say about one name: every address and every HTTPS record on a line of
// its own.
//
static void reportInFull(const std::string& name, const Lookup& lookup)
{
   const auto host = colored(name, Color::name);

   if (lookup.ec)
      out->error("{}: {}", host, lookup.ec.message());

   for (const auto& endpoint : lookup.endpoints)
      out->info("{}: {}", host, toText(endpoint.address()));

   if (isNoRecord(lookup.httpsEc))
      out->debug("{}: no HTTPS record", host);
   else if (lookup.httpsEc)
      out->warn("{}: HTTPS: {}", host, lookup.httpsEc.message());

   for (const auto& record : lookup.records)
      out->info("{}: HTTPS {}", host, toText(record));
}

//
// One name per line: the name, its first IPv4 address, its first IPv6 address and its HTTPS
// record, with a dash for whatever there is none of. What went wrong, if anything did, follows in
// parentheses.
//
static void reportCompact(const std::string& host, const Lookup& lookup, size_t width)
{
   const auto first = [&](bool v4, size_t width) {
      const auto it = std::ranges::find(
         lookup.endpoints, v4, [](const auto& endpoint) { return endpoint.address().is_v4(); });
      return it == lookup.endpoints.end() ? std::format("{:{}}", "-", width)
                                          : toText(it->address(), width);
   };

   std::string https;
   for (const auto& record : lookup.records)
      https += (https.empty() ? "" : "; ") + toText(record);

   //
   // Both questions usually fail the same way -- no server, no answer -- and once is enough then.
   //
   std::string failure = lookup.ec ? lookup.ec.message() : std::string();
   if (lookup.httpsEc && !isNoRecord(lookup.httpsEc) && lookup.httpsEc != lookup.ec)
      failure += (failure.empty() ? "" : "; ") + ("HTTPS: " + lookup.httpsEc.message());

   std::println("{}  {}  {}  {}{}", colored(std::format("{:{}}", host, width), Color::name),
                first(true, 15), first(false, 39), https.empty() ? "-" : https,
                failure.empty() ? "" : std::format("  ({})", failure));

   //
   // The rows are the progress report as well. Only a terminal gets each line as it is written,
   // a pipe would sit on them until its buffer is full.
   //
   std::fflush(stdout);
}

Report::Report(const Config& config)
   : m_config(config), m_width(std::ranges::max(config.hosts, {}, &std::string::size).size()),
     m_waiting(config.ordered ? config.hosts.size() : 0)
{
}

void Report::add(size_t index, Lookup lookup)
{
   if (!m_config.ordered)
      return print(index, lookup);

   m_waiting[index] = std::move(lookup);
   for (; m_reported < m_waiting.size() && m_waiting[m_reported]; ++m_reported)
   {
      print(m_reported, *m_waiting[m_reported]);
      m_waiting[m_reported].reset();
   }
}

void Report::print(size_t index, const Lookup& lookup) const
{
   const auto& host = m_config.hosts[index];
   if (m_config.file.empty())
      reportInFull(host, lookup);
   else
      reportCompact(host, lookup, m_width);
}
