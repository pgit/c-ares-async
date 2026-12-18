// Copyright (c) 2026 Peter Eisenlohr
// SPDX-License-Identifier: BSL-1.0

//
// What this program needs of its event loop, Corosio, beyond what the library has of it:
//
//    Context                 -- the event loop to run everything on
//    run_main()              -- spawn the lookups, cancel them on a signal, run the loop
//    next_to_run()           -- what a resolver needs running while it is used
//    when_all()              -- the workers of --concurrency, all of them at once
//    cancelled()
//    native_resolver         -- Corosio's own resolver, which --native compares against
//    make_address()          -- a host name that is an address already
//
#pragma once

#include "utils.hpp"

#include <c_ares_async/resolver.hpp>
#include <c_ares_async/types.hpp>

#include <boost/capy/error.hpp>
#include <boost/capy/ex/run_async.hpp>
#include <boost/capy/ex/this_coro.hpp>
#include <boost/capy/results.hpp>
#include <boost/capy/task.hpp>
#include <boost/capy/when_all.hpp>
#include <boost/capy/when_any.hpp>
#include <boost/corosio/io_context.hpp>
#include <boost/corosio/ip_address.hpp>
#include <boost/corosio/resolver.hpp>
#include <boost/corosio/signal_set.hpp>

#include <spdlog/spdlog.h>

#include <csignal>
#include <exception>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

namespace app
{

//
// The event loop. Everything runs on this one, on the one thread that main() gives it.
//
using Context = boost::corosio::io_context;

//
// The executor of 'context', as the library takes it.
//
inline c_ares_async::Executor executor_of(Context& context)
{
   return c_ares_async::Executor(context.get_executor());
}

//
// Runs 'task' on 'context' until it is through, and cancels it on SIGINT or SIGTERM -- rather
// than stopping the context, so that everything gets a chance to unwind: the pending request
// belongs to c-ares, the event loop knows nothing about it.
//
// The signal handling is a task of its own, since what Corosio offers is a signal to wait for
// rather than a callback. Stopping the lookups is a stop request on the task that runs them.
//
// With 'verbose' the loop is stepped one completion at a time, with a ruler printed per step.
// What the task threw comes back out of here.
//
inline void run_main(Context& context, c_ares_async::Task<void> task, bool verbose)
{
   const auto executor = executor_of(context);

   std::stop_source stop;
   std::exception_ptr failed;

   boost::corosio::signal_set signals(context, SIGINT, SIGTERM);

   boost::capy::run_async(
      executor, []() noexcept {}, [](std::exception_ptr) noexcept {})(
      [](boost::corosio::signal_set& signals, std::stop_source& stop) -> c_ares_async::Task<void> {
         auto [ec, signal] = co_await signals.wait();
         if (ec)
            co_return; // cancelled, which is what the lookups being through does

         spdlog::warn("received signal {}, stopping...", signal);
         stop.request_stop();
      }(signals, stop));

   boost::capy::run_async(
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

//
// The resolver's run(), next to 'work' under capy::when_any. The work wins once it is through,
// which stops run(), and both are done before this is. It never fails, so that it is the winner
// whatever came of it -- when_any takes nothing that fails for one -- and once a stop request has
// stopped run() as well.
//
template <typename T>
inline c_ares_async::Task<T> next_to_run(c_ares_async::resolver& resolver,
                                         c_ares_async::Task<T> work)
{
   if constexpr (std::is_void_v<T>)
   {
      std::ignore = co_await boost::capy::when_any(
         resolver.run(), [](c_ares_async::Task<void> work) -> c_ares_async::IoTask<> {
            co_await std::move(work);
            co_return {};
         }(std::move(work)));
   }
   else
   {
      auto winner = co_await boost::capy::when_any(
         resolver.run(), [](c_ares_async::Task<T> work) -> c_ares_async::IoTask<T> {
            auto result = co_await std::move(work);
            co_return {c_ares_async::error_code(), std::move(result)};
         }(std::move(work)));

      co_return std::get<2>(std::move(winner));
   }
}

//
// Runs every one of 'tasks' at once and waits for all of them.
//
// capy::when_all() takes a range of operations that yield capy::results, so every task is wrapped
// in one that yields an empty one. A stop request reaches all of them, as it is the token of the
// coroutine awaiting here that they run with.
//
inline c_ares_async::Task<void> when_all(std::vector<c_ares_async::Task<void>> tasks)
{
   const auto wrap =
      [](c_ares_async::Task<void> task) -> c_ares_async::Task<boost::capy::results<>> {
      co_await std::move(task);
      co_return boost::capy::results<>{};
   };

   std::vector<c_ares_async::Task<boost::capy::results<>>> operations;
   operations.reserve(tasks.size());
   for (auto& task : tasks)
      operations.push_back(wrap(std::move(task)));

   std::ignore = co_await boost::capy::when_all(std::move(operations));
}

//
// Whether the calling coroutine has been asked to stop. A stop request is nothing a coroutine is
// unwound for: it stops what is being awaited, and the coroutine goes on. Asking this is not the
// same as looking at the error of a lookup: an answer that was already on its way when the signal
// came is a good one.
//
inline c_ares_async::Task<bool> cancelled()
{
   co_return (co_await boost::capy::this_coro::stop_token).stop_requested();
}

//
// Corosio's own resolver, which is what --native is for: a getaddrinfo() on a thread of its own,
// addresses and nothing else.
//
class native_resolver
{
public:
   explicit native_resolver(const c_ares_async::Executor& executor) : resolver_(executor.context())
   {
   }

   static constexpr std::string_view name = "the Corosio resolver";

   //
   // Corosio has a pool of threads for the blocking calls (io_context_options::threads), so a
   // handful of lookups do go out at the same time -- just not as many as --concurrency asks for.
   //
   static constexpr std::string_view concurrency_note =
      "the Corosio resolver has as many lookups in flight as its thread pool has threads";

   c_ares_async::IoTask<c_ares_async::resolver::results_type> resolve(const std::string& host,
                                                                      const std::string& service)
   {
      auto [ec, endpoints] = co_await resolver_.resolve(host, service);
      co_return std::tuple{ec, std::move(endpoints)};
   }

private:
   boost::corosio::resolver resolver_;
};

//
// 'text' as an address, or nothing where it is a name. A name that is an address already is no
// name to hang a record on, and c-ares answers it without a query.
//
inline std::optional<c_ares_async::IpAddress> make_address(std::string_view text)
{
   auto [ec, address] = boost::corosio::make_ip_address(text);
   return ec ? std::nullopt : std::optional(address);
}

} // namespace app
