// Copyright (c) 2026 Peter Eisenlohr
// SPDX-License-Identifier: BSL-1.0

//
// Resolves the host names given on the command line, or those of the URLs listed in a file, using
// c-ares driven by the event loop of Corosio. With --native, the resolver of Corosio itself (a
// getaddrinfo() call on a thread of its own) is used instead, which is the behaviour to compare
// against. ../asio/resolve.cpp is the same for a program that is Asio's, and ../resolve has what
// the two share.
//
// Nothing is started here that is not waited for: what runs at the same time does so under
// when_all() and when_any(). So a coroutine takes its executor from capy::this_coro::executor,
// which is a reference into the frame of run_async(), and nobody has to hand it one.
//
#include "resolve/config.hpp"
#include "resolve/report.hpp"
#include "resolve/utils.hpp"

#include <c_ares_async/resolver.hpp>

#include <boost/capy/ex/run_async.hpp>
#include <boost/capy/ex/this_coro.hpp>
#include <boost/capy/when_all.hpp>
#include <boost/capy/when_any.hpp>
#include <boost/corosio/io_context.hpp>
#include <boost/corosio/resolver.hpp>
#include <boost/corosio/signal_set.hpp>

#include <ares.h>

#include <algorithm>
#include <csignal>
#include <cstdlib>
#include <exception>
#include <functional>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace capy = boost::capy;
namespace corosio = boost::corosio;

using c_ares_async::IoTask;
using c_ares_async::Task;

using LookupFunction = std::function<Task<Lookup>(const std::string& host)>;

//
// Looks up config.hosts using 'lookup', with at most config.concurrency of them in flight at any
// time.
//
static Task<void> resolveAll(const Config& config, LookupFunction lookup)
{
   const auto& hosts = config.hosts;
   Report report(config);
   size_t next = 0; // the name the next free worker takes

   //
   // One worker is one lookup in flight: it takes the next name, waits for the answer, prints it
   // and comes back for more. All of them run on the one thread and only ever switch at a
   // co_await, so they can share the above without further ado.
   //
   auto worker = [&]() -> IoTask<> {
      //
      // A stop request does not unwind a coroutine: it stops what is being awaited, and the
      // coroutine goes on. So whether there was one is what to ask, not the lookup's error: an
      // answer that was already on its way when the signal came is a good one, and going by that
      // alone the worker would start on the next name with nobody left to stop it.
      //
      const auto stop = co_await capy::this_coro::stop_token;

      while (next < hosts.size() && !stop.stop_requested())
      {
         const auto index = next++;
         auto result = co_await lookup(hosts[index]);
         if (!stop.stop_requested())
            report.add(index, std::move(result));
      }

      co_return {};
   };

   const auto count = std::min<size_t>(config.concurrency, hosts.size());
   out->debug("resolving {} name(s), {} at a time", hosts.size(), count);

   std::vector<IoTask<>> workers;
   workers.reserve(count);
   for (size_t i = 0; i < count; ++i)
      workers.push_back(worker());

   std::ignore = co_await capy::when_all(std::move(workers));
}

// --------------------------------------------------------------------------------------------------

static constexpr std::string_view native = "the Corosio resolver";

static Task<Lookup> lookupWithNative(const Config& config, const std::string& host)
{
   out->debug("resolving {}:{}...", host, config.service);

   //
   // One for each lookup, as a resolver of Corosio's takes no more than one at a time.
   //
   corosio::resolver resolver(co_await capy::this_coro::executor);
   auto [ec, endpoints] = co_await resolver.resolve(host, config.service);

   co_return Lookup{.ec = ec, .endpoints = std::move(endpoints)};
}

static Task<void> resolveWithNative(const Config& config)
{
   if (!config.servers.empty())
      out->warn("--server is not supported by {}, ignoring it", native);

   //
   // getaddrinfo() answers with addresses and nothing else, so this path is addresses only. And it
   // blocks, for which Corosio has a pool of threads. That is a single one unless
   // io_context_options::thread_pool_size says otherwise: not as many as --concurrency asks for.
   //
   out->debug("{} cannot look up HTTPS records", native);
   if (config.concurrency > 1)
      out->debug("{} has as many lookups in flight as its thread pool has threads", native);

   co_await resolveAll(config,
                       [&](const std::string& host) { return lookupWithNative(config, host); });
}

// --------------------------------------------------------------------------------------------------

//
// Everything asked about one name.
//
static Task<Lookup> lookupWithAres(c_ares_async::resolver& resolver, const Config& config,
                                   const std::string& host)
{
   out->debug("resolving {}:{}...", host, config.service);

   Lookup lookup;

   //
   // An address is no name to hang a record on, so there is only one question to ask -- and
   // c-ares answers that one without a query. A list of URLs has such hosts in it sooner or later.
   //
   if (makeAddress(host))
   {
      std::tie(lookup.ec, lookup.endpoints) = co_await resolver.resolve(host, config.service);
      co_return lookup;
   }

   //
   // The addresses and the HTTPS record (RFC 9460) are two separate questions, so they go out
   // together rather than one after the other: c-ares has no trouble keeping several queries in
   // flight on a channel, and with --dot they share the connection as well as the round trip.
   //
   // Each of them leaves its own answer behind and comes back without an error, as when_all()
   // gives up on the first one: the missing HTTPS record of a name -- the common case -- would cut
   // the addresses short.
   //
   auto addresses = [&]() -> IoTask<> {
      std::tie(lookup.ec, lookup.endpoints) = co_await resolver.resolve(host, config.service);
      co_return {};
   };

   auto records = [&]() -> IoTask<> {
      std::tie(lookup.httpsEc, lookup.records) = co_await resolver.resolve_https(host);
      co_return {};
   };

   std::ignore = co_await capy::when_all(addresses(), records());

   lookup.tidy();
   co_return lookup;
}

//
// c-ares takes addresses for its servers and nothing else, so a name on --server has to be looked
// up before there is anybody to ask -- the regular way, of the servers from /etc/resolv.conf and
// in the clear, whatever the queries proper are meant to go out as. Returns nothing if a name
// cannot be looked up, having said why.
//
static Task<std::optional<std::string>> lookupServers(std::string_view servers)
{
   //
   // Only if there is a name to look up at all.
   //
   std::unique_ptr<c_ares_async::resolver> resolver;
   std::string addresses;

   for (const auto server : serversOf(servers))
   {
      const auto named = serverName(server);
      if (!named)
      {
         addServer(addresses, server);
         continue;
      }

      if (!resolver)
      {
         resolver = std::make_unique<c_ares_async::resolver>(co_await capy::this_coro::executor);
         resolver->set_logger(&logToSpdlog);
      }

      out->debug("looking up DNS server {}...", named->name);

      Lookup lookup;
      auto work = [&]() -> IoTask<> {
         std::tie(lookup.ec, lookup.endpoints) =
            co_await resolver->resolve(std::string(named->name), "");
         co_return {}; // done, whatever came of it, which stops run()
      };
      std::ignore = co_await capy::when_any(resolver->run(), work());

      if (lookup.ec || lookup.endpoints.empty())
      {
         reportServerFailure(named->name, lookup.ec);
         co_return std::nullopt;
      }

      //
      // Only the first address the name has becomes a server -- the one c-ares sorted to the
      // front as the best to reach from here. Taking them all looks like failover for free, but
      // c-ares gives every query its tries once per server, with the timeout doubling each time
      // round: a name nobody has an answer for is given up on after 3 attempts with one server
      // and after 12 with the four a public resolver's name comes to, and a long list of names
      // then spends most of its time waiting for those.
      //
      addServer(addresses, serverAddress(*named, lookup.endpoints.front().address()));
   }

   co_return addresses;
}

static Task<void> resolveWithAres(const Config& config)
{
   const auto servers = co_await lookupServers(config.servers);
   if (!servers)
      co_return;

   c_ares_async::resolver resolver(co_await capy::this_coro::executor, config.tls);
   resolver.set_logger(&logToSpdlog);
   if (auto ec = resolver.set_servers(*servers))
   {
      out->error("--server '{}': {}", config.servers, ec.message());
      co_return;
   }

   //
   // The resolver does its waiting in run(), next to the lookups. They win once they are through,
   // which stops run(), and both are done before when_any() is.
   //
   auto work = [&]() -> IoTask<> {
      co_await resolveAll(
         config, [&](const std::string& host) { return lookupWithAres(resolver, config, host); });
      co_return {};
   };
   std::ignore = co_await capy::when_any(resolver.run(), work());
}

// --------------------------------------------------------------------------------------------------

//
// Runs 'task' on a context of its own until it is through, and cancels it on SIGINT or SIGTERM --
// rather than stopping the context, so that everything gets a chance to unwind: the pending request
// belongs to c-ares, the event loop knows nothing about it.
//
// The signal handling is a task of its own, since what Corosio offers is a signal to wait for
// rather than a callback. Stopping the lookups is a stop request on the task that runs them.
//
// With 'verbose' the loop is stepped one completion at a time, with a ruler printed per step.
// What the task threw comes back out of here.
//
static void runUntilDone(Task<void> task, bool verbose)
{
   corosio::io_context context;
   const auto executor = context.get_executor();

   std::stop_source stop;
   std::exception_ptr failed;

   corosio::signal_set signals(context, SIGINT, SIGTERM);

   capy::run_async(
      executor, []() noexcept {}, [](std::exception_ptr) noexcept {})(
      [](corosio::signal_set& signals, std::stop_source& stop) -> Task<void> {
         auto [ec, signal] = co_await signals.wait();
         if (ec)
            co_return; // cancelled, which is what the lookups being through does

         out->warn("received signal {}, stopping...", signal);
         stop.request_stop();
      }(signals, stop));

   capy::run_async(
      executor, stop.get_token(), [&]() noexcept { signals.cancel(); },
      [&](std::exception_ptr ep) noexcept {
         signals.cancel();
         failed = ep;
      })(std::move(task));

   if (verbose)
      run(context); // one line per completion, with timing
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

   setupLogging(*config);

   //
   // c-ares' library initialization is the program's to do, not the resolver's: once, before any
   // other c-ares function and before the program has a thread besides this one, and the cleanup
   // once they are all gone again. Linux would do without, but that is what c-ares asks for, see
   // https://linux.die.net/man/3/ares_library_init.
   //
   if (const int status = ares_library_init(ARES_LIB_INIT_ALL); status != ARES_SUCCESS)
   {
      out->error("ares_library_init: {}", ares_strerror(status));
      return EXIT_FAILURE;
   }

   //
   // The context is gone when this is back, and so are the threads of its pool. The loop is stepped
   // with a ruler per completion only at -vv.
   //
   runUntilDone(config->native ? resolveWithNative(*config) : resolveWithAres(*config),
                config->verbosity > 1);

   ares_library_cleanup();
   return EXIT_SUCCESS;
}
