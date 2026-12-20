// Copyright (c) 2026 Peter Eisenlohr
// SPDX-License-Identifier: BSL-1.0

//
// ../corosio/resolve.cpp, for a program that is Asio's: its context, its coroutines, its signal
// handling, and one event loop. The library is reached through the bridge. make_asio_backend() has
// the resolver wait on Asio's event loop, and capy_spawn() makes an operation of Asio's out of each
// lookup.
//
// With --native, the resolver of Asio itself is used instead of c-ares. DNS over QUIC and DNS over
// HTTPS are there on Corosio only.
//
#include "resolve/config.hpp"
#include "resolve/report.hpp"
#include "resolve/utils.hpp"

#include <c_ares_async/ext/asio/capy_spawn.hpp>
#include <c_ares_async/ext/asio/io_backend.hpp>
#include <c_ares_async/resolver.hpp>

#include <boost/asio/any_io_executor.hpp>
#include <boost/asio/as_tuple.hpp>
#include <boost/asio/awaitable.hpp>
#include <boost/asio/bind_cancellation_slot.hpp>
#include <boost/asio/cancellation_signal.hpp>
#include <boost/asio/cancellation_state.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/deferred.hpp>
#include <boost/asio/experimental/parallel_group.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/signal_set.hpp>
#include <boost/asio/this_coro.hpp>

#include <ares.h>

#include <algorithm>
#include <csignal>
#include <cstdlib>
#include <exception>
#include <functional>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace asio = boost::asio;

using asio::awaitable;
using asio::experimental::make_parallel_group;
using asio::experimental::wait_for_all;
using c_ares_async::capy_spawn;

using LookupFunction = std::function<awaitable<Lookup>(const std::string& host)>;

//
// Whether the calling coroutine has been cancelled.
//
static awaitable<bool> cancelled()
{
   const auto state = co_await asio::this_coro::cancellation_state;
   co_return state.cancelled() != asio::cancellation_type::none;
}

//
// Looks up config.hosts using 'lookup', with at most config.concurrency of them in flight at any
// time.
//
static awaitable<void> resolveAll(const Config& config, LookupFunction lookup)
{
   const auto& hosts = config.hosts;
   Report report(config);
   size_t next = 0; // the name the next free worker takes

   //
   // One worker is one lookup in flight: it takes the next name, waits for the answer, prints it
   // and comes back for more. All of them run on the one thread and only ever switch at a
   // co_await, so they can share the above without further ado.
   //
   auto worker = [&]() -> awaitable<void> {
      //
      // A cancellation is something to look at here, rather than something that unwinds the
      // coroutine at its next co_await. Each worker is started by co_spawn(), and so has a setting
      // of its own for that.
      //
      // And it is the cancellation to ask about, not the lookup's error: an answer that was already
      // on its way when the signal came is a good one, and going by that alone the worker would
      // start on the next name with nobody left to stop it.
      //
      co_await asio::this_coro::throw_if_cancelled(false);

      while (next < hosts.size() && !co_await cancelled())
      {
         const auto index = next++;
         auto result = co_await lookup(hosts[index]);
         if (!co_await cancelled())
            report.add(index, std::move(result));
      }
   };

   //
   // One that came before the workers are there is not passed on to them.
   //
   if (co_await cancelled())
      co_return;

   const auto count = std::min<size_t>(config.concurrency, hosts.size());
   out->debug("resolving {} name(s), {} at a time", hosts.size(), count);

   const auto executor = co_await asio::this_coro::executor;
   const auto spawn = [&] { return asio::co_spawn(executor, worker(), asio::deferred); };

   std::vector<decltype(spawn())> workers;
   workers.reserve(count);
   for (size_t i = 0; i < count; ++i)
      workers.push_back(spawn());

   auto [order, errors] =
      co_await make_parallel_group(std::move(workers)).async_wait(wait_for_all(), asio::deferred);

   for (const auto& error : errors)
      if (error)
         std::rethrow_exception(error);
}

// --------------------------------------------------------------------------------------------------

static constexpr std::string_view native = "the Asio resolver";

//
// An endpoint of Asio's, as one of Corosio's, which are those of the library.
//
static c_ares_async::TcpEndpoint toEndpoint(const asio::ip::tcp::endpoint& endpoint)
{
   namespace corosio = boost::corosio;

   const auto address = endpoint.address();
   if (address.is_v4())
      return {corosio::ipv4_address(address.to_v4().to_bytes()), endpoint.port()};

   const auto v6 = address.to_v6();
   return {corosio::ipv6_address(v6.to_bytes(), v6.scope_id()), endpoint.port()};
}

static awaitable<Lookup> lookupWithNative(asio::ip::tcp::resolver& resolver, const Config& config,
                                          const std::string& host)
{
   out->debug("resolving {}:{}...", host, config.service);
   auto [ec, results] =
      co_await resolver.async_resolve(host, config.service, asio::as_tuple(asio::deferred));

   Lookup lookup{.ec = ec};
   for (const auto& result : results)
      lookup.endpoints.push_back(toEndpoint(result.endpoint()));

   co_return lookup;
}

static awaitable<void> resolveWithNative(const Config& config)
{
   co_await asio::this_coro::throw_if_cancelled(false);

   if (!config.servers.empty())
      out->warn("--server is not supported by {}, ignoring it", native);

   //
   // getaddrinfo() answers with addresses and nothing else, so this path is addresses only. And it
   // blocks: however many lookups are handed over at once, Asio calls it on a single thread unless
   // its resolver.threads configuration says otherwise.
   //
   out->debug("{} cannot look up HTTPS records", native);
   if (config.concurrency > 1)
      out->debug("{} works through its lookups one at a time", native);

   asio::ip::tcp::resolver resolver(co_await asio::this_coro::executor);
   co_await resolveAll(
      config, [&](const std::string& host) { return lookupWithNative(resolver, config, host); });
}

// --------------------------------------------------------------------------------------------------

//
// Everything asked about one name.
//
static awaitable<Lookup> lookupWithAres(c_ares_async::resolver& resolver, const Config& config,
                                        const std::string& host)
{
   out->debug("resolving {}:{}...", host, config.service);

   const auto executor = co_await asio::this_coro::executor;

   //
   // An address is no name to hang a record on, so there is only one question to ask -- and
   // c-ares answers that one without a query. A list of URLs has such hosts in it sooner or later.
   //
   if (makeAddress(host))
   {
      auto [ec, endpoints] = co_await capy_spawn(executor)(resolver.resolve(host, config.service));
      co_return Lookup{.ec = ec, .endpoints = std::move(endpoints)};
   }

   //
   // The addresses and the HTTPS record (RFC 9460) are two separate questions, so they go out
   // together rather than one after the other: c-ares has no trouble keeping several queries in
   // flight on a channel, and with --dot they share the connection as well as the round trip.
   //
   // Waiting for all of them is what keeps them apart: the missing HTTPS record of a name is the
   // common case, and should not cut the addresses short.
   //
   auto [order, addressError, addresses, recordError, records] =
      co_await make_parallel_group(capy_spawn(executor)(resolver.resolve(host, config.service)),
                                   capy_spawn(executor)(resolver.resolve_https(host)))
         .async_wait(wait_for_all(), asio::deferred);

   for (const auto& error : {addressError, recordError})
      if (error)
         std::rethrow_exception(error);

   Lookup lookup;
   std::tie(lookup.ec, lookup.endpoints) = std::move(addresses);
   std::tie(lookup.httpsEc, lookup.records) = std::move(records);
   lookup.tidy();
   co_return lookup;
}

//
// c-ares takes addresses for its servers and nothing else, so a name on --server has to be looked
// up before there is anybody to ask -- the regular way, of the servers from /etc/resolv.conf and
// in the clear, whatever the queries proper are meant to go out as. Returns nothing if a name
// cannot be looked up, having said why.
//
static awaitable<std::optional<std::string>> lookupServers(std::string_view servers)
{
   const auto executor = co_await asio::this_coro::executor;
   std::string addresses;

   for (const auto server : serversOf(servers))
   {
      const auto named = serverName(server);
      if (!named)
      {
         addServer(addresses, server);
         continue;
      }

      out->debug("looking up DNS server {}...", named->name);

      c_ares_async::resolver resolver(c_ares_async::make_asio_backend(executor));
      resolver.set_logger(&logToSpdlog);
      resolver.launch();
      const auto [ec, endpoints] =
         co_await capy_spawn(executor)(resolver.resolve(std::string(named->name), ""));
      co_await capy_spawn(executor)(resolver.join());

      if (ec || endpoints.empty())
      {
         reportServerFailure(named->name, ec);
         co_return std::nullopt;
      }

      if (co_await cancelled())
         co_return std::nullopt;

      //
      // Only the first address the name has becomes a server, see ../corosio/resolve.cpp for why.
      //
      addServer(addresses, serverAddress(*named, endpoints.front().address()));
   }

   co_return addresses;
}

static awaitable<void> resolveWithAres(const Config& config)
{
   //
   // Not unwound by a cancellation, as the resolver has to be joined before it goes.
   //
   co_await asio::this_coro::throw_if_cancelled(false);

   const auto servers = co_await lookupServers(config.servers);
   if (!servers)
      co_return;

   const auto executor = co_await asio::this_coro::executor;

   c_ares_async::resolver resolver(c_ares_async::make_asio_backend(executor), config.tls);
   resolver.set_logger(&logToSpdlog);
   if (auto ec = resolver.set_servers(*servers))
   {
      out->error("--server '{}': {}", config.servers, ec.message());
      co_return;
   }

   //
   // The resolver does its waiting in what launch() starts, next to the lookups, until join() stops
   // it.
   //
   resolver.launch();
   co_await resolveAll(
      config, [&](const std::string& host) { return lookupWithAres(resolver, config, host); });
   co_await capy_spawn(executor)(resolver.join());
}

// --------------------------------------------------------------------------------------------------

//
// Runs 'task' on a context of its own until it is through, and cancels it on SIGINT or SIGTERM --
// rather than stopping the context, so that everything gets a chance to unwind: the pending request
// belongs to c-ares, the event loop knows nothing about it.
//
// With 'verbose' the loop is stepped one handler at a time, with a ruler printed per step. What the
// task threw comes back out of here.
//
static void runUntilDone(awaitable<void> task, bool verbose)
{
   asio::io_context context;
   asio::cancellation_signal cancellation;

   asio::signal_set signals(context, SIGINT, SIGTERM);
   signals.async_wait([&](const boost::system::error_code& ec, int signal) {
      if (ec)
         return; // cancelled, which is what the lookups being through does

      out->warn("received signal {}, stopping...", signal);
      cancellation.emit(asio::cancellation_type::terminal); // the one type capy_spawn() heeds
   });

   std::exception_ptr failed;
   asio::co_spawn(context, std::move(task),
                  asio::bind_cancellation_slot(cancellation.slot(), [&](std::exception_ptr error) {
                     signals.cancel();
                     failed = error;
                  }));

   if (verbose)
      run(context); // one line per handler, with timing
   else
      context.run();

   if (failed)
      std::rethrow_exception(failed);
}

int main(int argc, char* argv[])
{
   const auto config = parseConfig(argc, argv, native);
   if (!config)
      return config.error();

   if (config->tls.quic || config->tls.https)
   {
      std::cerr << (config->tls.quic ? "--doq" : "--doh")
                << " is not supported on Asio's event loop, only by 'resolve'\n";
      return EXIT_FAILURE;
   }

   setupLogging(*config);

   //
   // Before there is any other thread, and the cleanup once they are all gone, see
   // ../corosio/resolve.cpp.
   //
   if (const int status = ares_library_init(ARES_LIB_INIT_ALL); status != ARES_SUCCESS)
   {
      out->error("ares_library_init: {}", ares_strerror(status));
      return EXIT_FAILURE;
   }

   //
   // The context is gone when this is back, and so is the thread it has for --native. The loop is
   // stepped with a ruler per handler only at -vv.
   //
   runUntilDone(config->native ? resolveWithNative(*config) : resolveWithAres(*config),
                config->verbosity > 1);

   ares_library_cleanup();
   return EXIT_SUCCESS;
}
