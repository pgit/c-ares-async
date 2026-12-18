// Copyright (c) 2026 Peter Eisenlohr
// SPDX-License-Identifier: BSL-1.0

//
// The bridge between Asio and Capy, from the Asio side: a program that has nothing but an
// asio::io_context, and calls the resolver from there with capy_spawn(). That the resolver itself
// works on Asio's event loop is what the other tests of this program are for.
//
#include "../resolver_fixture.hpp"

#include <c_ares_async/ext/asio/capy_spawn.hpp>

#include <boost/asio/as_tuple.hpp>
#include <boost/asio/awaitable.hpp>
#include <boost/asio/bind_cancellation_slot.hpp>
#include <boost/asio/bind_executor.hpp>
#include <boost/asio/cancel_after.hpp>
#include <boost/asio/cancellation_signal.hpp>
#include <boost/asio/deferred.hpp>
#include <boost/asio/detached.hpp>
#include <boost/asio/strand.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/asio/use_future.hpp>
#include <boost/capy/when_any.hpp>

#include <chrono>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <tuple>

namespace asio = boost::asio;

using c_ares_async::capy_spawn;
using c_ares_async::error_code;
using c_ares_async::IoTask;
using c_ares_async::make_ares_error;
using c_ares_async::make_asio_backend;
using c_ares_async::Task;
using testing::ElementsAre;
using testing::IsEmpty;

using lookup_result = c_ares_async::results<c_ares_async::resolver::results_type>;

namespace
{

const error_code canceled = c_ares_async::errors::canceled;

Task<int> yields(int value) { co_return value; }
Task<void> nothing() { co_return; }

Task<int> throws()
{
   throw std::runtime_error("thrown by the task");
   co_return 0;
}

} // namespace

// --------------------------------------------------------------------------------------------------

class CapySpawn : public resolver_fixture
{
};

TEST_F(CapySpawn, IsAwaitedInACoroutineOfAsios)
{
   server.add_address("www.example.test", "192.0.2.1");

   //
   // Start to finish in one: the resolver is made, launched, asked and joined by a coroutine that
   // is Asio's, on its own executor.
   //
   const auto lookup = [](std::string servers) -> asio::awaitable<lookup_result> {
      const auto executor = co_await asio::this_coro::executor;

      c_ares_async::resolver resolver(make_asio_backend(executor));
      EXPECT_FALSE(resolver.set_servers(servers));
      resolver.launch();

      auto result = co_await capy_spawn(executor)(resolver.resolve("www.example.test", "443"));
      co_await capy_spawn(executor)(resolver.join());
      co_return result;
   };

   const auto [ec, endpoints] = ::run(context, lookup(server.address()));
   EXPECT_FALSE(ec) << ec.message();
   EXPECT_THAT(endpoints, ElementsAre(endpoint("192.0.2.1", 443)));
}

TEST_F(CapySpawn, TakesACallback)
{
   server.add_address("www.example.test", "192.0.2.1");

   std::optional<lookup_result> result;
   capy_spawn(context.get_executor())(resolver.resolve("www.example.test", "443"),
                                      [&](std::exception_ptr error, lookup_result found) {
                                         EXPECT_FALSE(error);
                                         result = std::move(found);
                                      });

   EXPECT_FALSE(result.has_value());
   ASSERT_TRUE(run_until([&] { return result.has_value(); }));
   EXPECT_THAT(std::get<1>(*result), ElementsAre(endpoint("192.0.2.1", 443)));
}

TEST_F(CapySpawn, TakesAnyOtherToken)
{
   auto future = capy_spawn(context.get_executor())(yields(42), asio::use_future);
   auto done = capy_spawn(context.get_executor())(nothing(), asio::use_future);
   capy_spawn(context.get_executor())(yields(1), asio::detached);

   const auto ready = [](auto& future) {
      return future.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
   };
   ASSERT_TRUE(run_until([&] { return ready(future) && ready(done); }));
   EXPECT_EQ(future.get(), 42);
}

TEST_F(CapySpawn, CompletesAFutureOnTheThreadOfTheContext)
{
   //
   // use_future has an executor of its own, which is not to have the handler run on a thread of
   // Asio's: whoever runs the context until the future is ready would not hear of it.
   //
   auto future = capy_spawn(context.get_executor())(
      yields(1),
      asio::use_future([](std::exception_ptr, int) { return std::this_thread::get_id(); }));

   ASSERT_TRUE(run_until(
      [&] { return future.wait_for(std::chrono::seconds(0)) == std::future_status::ready; },
      std::chrono::seconds(2)));
   EXPECT_EQ(future.get(), std::this_thread::get_id());
}

TEST_F(CapySpawn, StartsADeferredOperationOnlyWhenAskedTo)
{
   server.add_address("www.example.test", "192.0.2.1");

   auto operation = capy_spawn(context.get_executor())(resolver.resolve("www.example.test", "443"),
                                                       asio::deferred);

   context.poll();
   EXPECT_THAT(server.queries(), IsEmpty()) << "nothing was asked for yet";

   std::optional<lookup_result> result;
   std::move(operation)([&](std::exception_ptr, lookup_result found) { result = found; });

   ASSERT_TRUE(run_until([&] { return result.has_value(); }));
   EXPECT_THAT(std::get<1>(*result), ElementsAre(endpoint("192.0.2.1", 443)));
}

TEST_F(CapySpawn, NeverCallsTheHandlerFromInside)
{
   bool initiating = true;
   bool called = false;
   asio::post(context, [&] {
      capy_spawn(context.get_executor())(yields(1), [&](std::exception_ptr, int) {
         EXPECT_FALSE(initiating);
         called = true;
      });
      initiating = false;
   });
   ASSERT_TRUE(run_until([&] { return called; }));
}

TEST_F(CapySpawn, CallsTheHandlerOnItsOwnExecutor)
{
   const auto strand = asio::make_strand(context);
   bool called = false;
   capy_spawn(context.get_executor())(yields(1),
                                      asio::bind_executor(strand, [&](std::exception_ptr, int) {
                                         EXPECT_TRUE(strand.running_in_this_thread());
                                         called = true;
                                      }));
   ASSERT_TRUE(run_until([&] { return called; }));
}

TEST_F(CapySpawn, HandsOverWhatTheTaskThrows)
{
   const auto call = [](asio::any_io_executor executor) -> asio::awaitable<int> {
      co_return co_await capy_spawn(executor)(throws());
   };
   EXPECT_THROW(::run(context, call(context.get_executor())), std::runtime_error);
}

TEST_F(CapySpawn, LetsTheHandlerThrowOutOfTheContext)
{
   capy_spawn(context.get_executor())(
      yields(1), [](std::exception_ptr, int) { throw std::runtime_error("by the handler"); });
   EXPECT_THROW(context.run_for(std::chrono::seconds(5)), std::runtime_error);
}

// --------------------------------------------------------------------------------------------------

TEST_F(CapySpawn, CancelsALookupWithItsCancellationSlot)
{
   server.set_silent(true);

   asio::cancellation_signal signal;
   std::optional<lookup_result> result;
   capy_spawn(context.get_executor())(
      resolver.resolve("www.example.test", "443"),
      asio::bind_cancellation_slot(
         signal.slot(), [&](std::exception_ptr, lookup_result found) { result = found; }));

   ASSERT_TRUE(run_until([&] { return !server.queries().empty(); }));
   EXPECT_FALSE(result.has_value());

   signal.emit(asio::cancellation_type::terminal);
   ASSERT_TRUE(run_until([&] { return result.has_value(); }, std::chrono::seconds(2)));
   EXPECT_EQ(std::get<0>(*result), canceled);
   EXPECT_THAT(std::get<1>(*result), IsEmpty());
}

TEST_F(CapySpawn, IsCancelledByATerminalCancellationOnly)
{
   //
   // A partial or a total cancellation promises a state that a task has no way of keeping, so it
   // is ignored, the way Asio asks of an operation that does not support it.
   //
   server.add_address("www.example.test", "192.0.2.1");
   server.add_address("mail.example.test", "192.0.2.1");

   const auto lookup = [&](const std::string& host, asio::cancellation_type type) {
      asio::cancellation_signal signal;
      std::optional<lookup_result> result;
      capy_spawn(context.get_executor())(
         resolver.resolve(host, "443"),
         asio::bind_cancellation_slot(
            signal.slot(), [&](std::exception_ptr, lookup_result found) { result = found; }));

      signal.emit(type);

      ASSERT_TRUE(run_until([&] { return result.has_value(); }));
      EXPECT_THAT(std::get<1>(*result), ElementsAre(endpoint("192.0.2.1", 443)));
   };

   lookup("www.example.test", asio::cancellation_type::partial);
   lookup("mail.example.test", asio::cancellation_type::total);
}

TEST_F(CapySpawn, IsNotCancelledOnceItIsDone)
{
   server.add_address("www.example.test", "192.0.2.1");
   server.add_address("mail.example.test", "192.0.2.2");

   asio::cancellation_signal signal;
   std::optional<lookup_result> result;
   capy_spawn(context.get_executor())(
      resolver.resolve("www.example.test", "443"),
      asio::bind_cancellation_slot(
         signal.slot(), [&](std::exception_ptr, lookup_result found) { result = found; }));
   ASSERT_TRUE(run_until([&] { return result.has_value(); }));
   EXPECT_FALSE(std::get<0>(*result)) << std::get<0>(*result).message();

   //
   // Too late for that one, and none of the business of the next, which is pending by then: a
   // cancellation that got through to the resolver would take that with it.
   //
   std::optional<lookup_result> next;
   capy_spawn(context.get_executor())(
      resolver.resolve("mail.example.test", "443"),
      [&](std::exception_ptr, lookup_result found) { next = found; });
   context.poll_one();
   signal.emit(asio::cancellation_type::terminal);

   ASSERT_TRUE(run_until([&] { return next.has_value(); }));
   EXPECT_THAT(std::get<1>(*next), ElementsAre(endpoint("192.0.2.2", 443)));
}

TEST_F(CapySpawn, IsTimedOutByAsio)
{
   server.set_silent(true);

   const auto lookup = [this](asio::any_io_executor executor) -> asio::awaitable<lookup_result> {
      co_return co_await capy_spawn(executor)(
         resolver.resolve("www.example.test", "443"),
         asio::cancel_after(std::chrono::milliseconds(50), asio::use_awaitable));
   };

   const auto [ec, endpoints] = ::run(context, lookup(context.get_executor()));
   EXPECT_EQ(ec, canceled);
}

TEST_F(CapySpawn, StopsARunThatIsDetachedWithASignal)
{
   //
   // The way to run a resolver without launch(): as an operation of Asio's that goes on until it is
   // cancelled. The fixture's is launched, so this is another one.
   //
   server.add_address("www.example.test", "192.0.2.1");
   c_ares_async::resolver other(executor());
   ASSERT_FALSE(other.set_servers(server.address()));

   asio::cancellation_signal stop;
   std::optional<error_code> ended;
   capy_spawn(context.get_executor())(
      other.run(), asio::bind_cancellation_slot(
                      stop.slot(), [&](std::exception_ptr, c_ares_async::results<> result) {
                         ended = std::get<0>(result);
                      }));

   const auto [ec, endpoints] = run(other.resolve("www.example.test", "443"));
   EXPECT_THAT(endpoints, ElementsAre(endpoint("192.0.2.1", 443)));
   EXPECT_FALSE(ended.has_value());

   stop.emit(asio::cancellation_type::terminal);
   ASSERT_TRUE(run_until([&] { return ended.has_value(); }));
   EXPECT_EQ(*ended, canceled);
}

// --------------------------------------------------------------------------------------------------

TEST_F(CapySpawn, LeavesNothingBehindInTheContext)
{
   //
   // With the resolver joined there is no wait, no timer and no work left that would keep the
   // context from running out. It is one of its own, as the server listens on the fixture's.
   //
   server.set_silent(true);

   asio::io_context other;
   c_ares_async::resolver owned(make_asio_backend(other.get_executor()));
   ASSERT_FALSE(owned.set_servers(server.address()));
   owned.launch();

   std::optional<lookup_result> result;
   capy_spawn(other.get_executor())(
      owned.resolve("www.example.test", "443"),
      [&](std::exception_ptr, lookup_result found) { result = std::move(found); });
   other.run_for(std::chrono::milliseconds(50));
   EXPECT_FALSE(other.stopped());
   EXPECT_FALSE(result.has_value());

   capy_spawn(other.get_executor())(owned.join(), asio::detached);
   other.run_for(std::chrono::seconds(2));
   EXPECT_TRUE(other.stopped()) << "something is still waiting";
   ASSERT_TRUE(result.has_value());
   EXPECT_EQ(std::get<0>(*result), canceled);
}

TEST_F(CapySpawn, IsUnwoundWithTheContext)
{
   //
   // A context that goes with a lookup, the resolver's run() and a timer pending on it: nothing is
   // resumed, the handler is never called, and the frames go. AddressSanitizer sees to the rest.
   //
   server.set_silent(true);

   auto held = std::make_shared<int>();
   const std::weak_ptr<int> frame = held;
   bool resumed = false;
   {
      asio::io_context other;
      const auto work = [](asio::any_io_executor executor, std::string servers,
                           std::shared_ptr<int>, bool& resumed) -> Task<void> {
         c_ares_async::resolver owned(make_asio_backend(executor));
         EXPECT_FALSE(owned.set_servers(servers));
         auto lookup = [&]() -> IoTask<> {
            std::ignore = co_await owned.resolve("www.example.test", "443");
            resumed = true;
            co_return {};
         };
         std::ignore = co_await boost::capy::when_any(owned.run(), lookup());
         resumed = true;
      };
      capy_spawn(other.get_executor())(
         work(other.get_executor(), server.address(), std::move(held), resumed),
         [&](std::exception_ptr) { resumed = true; });
      other.run_for(std::chrono::milliseconds(50));
      EXPECT_FALSE(frame.expired());
   }

   EXPECT_TRUE(frame.expired());
   EXPECT_FALSE(resumed);
}

#if C_ARES_ASYNC_ANYHTTP
TEST_F(CapySpawn, HasNoDnsOverQuicOrHttpsYet)
{
   for (const bool https : {false, true})
   {
      try
      {
         c_ares_async::resolver other(
            executor(), {.enabled = true, .quic = !https, .https = https, .verify = false});
         ADD_FAILURE() << "made a resolver";
      }
      catch (const c_ares_async::system_error& error)
      {
         EXPECT_EQ(error.code(), c_ares_async::errc::operation_not_supported);
      }
   }
}
#endif
