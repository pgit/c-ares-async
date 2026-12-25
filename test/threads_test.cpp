// Copyright (c) 2026 Peter Eisenlohr
// SPDX-License-Identifier: BSL-1.0

//
// Resolvers on contexts that more than one thread runs, on either event loop. A resolver is an I/O
// object like any other: it is for one thread at a time, which a strand sees to where its context
// runs on several, and any number of them may be busy at the same time, on whichever threads.
//
// That nothing crashed says little about threads. What these tests look at is where things run:
// the coroutines that wait for a lookup, and the resolver's own work, which is what it logs from.
// Both have to be on the executor that the resolver was given, every time. The thread sanitizer
// of the tsan preset sees to the rest.
//
#include "event_loop_fixture.hpp"
#include "fake_dns_server.hpp"
#include "test_certificate.hpp"

#include <c_ares_async/ext/asio/capy_spawn.hpp>
#include <c_ares_async/ext/asio/io_backend.hpp>
#include <c_ares_async/resolver.hpp>

#include <boost/asio/execution/executor.hpp>
#include <boost/asio/strand.hpp>
#include <boost/asio/use_future.hpp>

#include <boost/capy/ex/run_async.hpp>
#include <boost/capy/ex/strand.hpp>
#include <boost/capy/when_any.hpp>
#include <boost/corosio/io_context.hpp>
#include <boost/corosio/ip_address.hpp>

#include <boost/asio/io_context.hpp>
#include <boost/asio/post.hpp>

#if C_ARES_ASYNC_ANYHTTP
#include <anyhttp/ext/asio/executor.hpp>
#endif

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <exception>
#include <format>
#include <future>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

using c_ares_async::Task;
using transport = fake_dns_server::transport;

namespace
{

// --------------------------------------------------------------------------------------------------
//
// What the two event loops spell differently: a strand of the context, starting a coroutine on an
// executor with its result to come back as a future, and what a resolver on an executor is made
// with. Each is overloaded on the event loop's types, so that a test is the same code on either,
// with the type of its context the only difference, see on_the_tests_loop().
//
template <typename Executor>
constexpr bool is_asio_executor = boost::asio::execution::is_executor<Executor>::value;

auto make_strand(boost::asio::io_context& context) { return boost::asio::make_strand(context); }
auto make_strand(boost::corosio::io_context& context)
{
   return boost::capy::strand(context.get_executor());
}

template <typename Executor, typename T>
std::future<T> spawn(const Executor& executor, Task<T> task)
{
   if constexpr (is_asio_executor<Executor>)
      return c_ares_async::capy_spawn(executor)(std::move(task), boost::asio::use_future);
   else
   {
      auto promise = std::make_shared<std::promise<T>>();
      auto future = promise->get_future();
      boost::capy::run_async(
         executor, [promise](T value) noexcept { promise->set_value(std::move(value)); },
         [promise](std::exception_ptr error) noexcept { promise->set_exception(error); })(
         std::move(task));

      return future;
   }
}

template <typename Executor>
auto backend_for(const Executor& executor)
{
   if constexpr (is_asio_executor<Executor>)
      return c_ares_async::make_asio_backend(executor);
   else
      return executor;
}

//
// Runs 'body' with the type of the context of the event loop the tests are on, see
// test_event_loop(), as a std::type_identity of it.
//
template <typename Body>
void on_the_tests_loop(Body body)
{
   if (test_event_loop() == event_loop::asio)
      body(std::type_identity<boost::asio::io_context>());
   else
      body(std::type_identity<boost::corosio::io_context>());
}

c_ares_async::TcpEndpoint endpoint(std::string_view address, unsigned short port)
{
   auto [ec, parsed] = boost::corosio::make_ip_address(address);
   if (ec)
      throw std::system_error(ec, "make_ip_address");

   return {parsed, port};
}

// --------------------------------------------------------------------------------------------------

constexpr int names = 256; // in the zone: host0.example.test to host255.example.test
constexpr int threads = 4; // that run a context, where there is one for all of them

std::string host(int i) { return std::format("host{}.example.test", i); }
std::string address(int i) { return std::format("192.0.2.{}", i); }

//
// What a coroutine that looks up names found.
//
struct tally
{
   int resolved = 0; // names that came back as the zone has them, address and HTTPS record
   int elsewhere = 0; // lookups after which the coroutine was not resumed on its executor

   tally& operator+=(const tally& other)
   {
      resolved += other.resolved;
      elsewhere += other.elsewhere;
      return *this;
   }
};

//
// Looks up 'count' names from 'first' on, each for its address and then for its HTTPS record.
// The coroutine runs on 'executor', and has to be back on it after every lookup.
//
template <typename Executor>
Task<tally> look_up(c_ares_async::resolver& resolver, Executor executor, int first, int count)
{
   tally result;
   for (int i = first; i < first + count; ++i)
   {
      const auto [ec, endpoints] = co_await resolver.resolve(host(i), "443");
      result.elsewhere += executor.running_in_this_thread() ? 0 : 1;

      const auto [https_ec, records] = co_await resolver.resolve_https(host(i));
      result.elsewhere += executor.running_in_this_thread() ? 0 : 1;

      if (!ec && endpoints.size() == 1 && endpoints.front() == endpoint(address(i), 443) &&
          !https_ec && records.size() == 1)
         ++result.resolved;
   }

   co_return result;
}

//
// What a resolver needs running while it is used, which is its run(): next to the lookups under
// when_any, which stops it once they are through. The other way is to launch it on its own, and to
// join it before the resolver goes.
//
Task<tally> next_to_run(c_ares_async::resolver& resolver, Task<tally> lookups)
{
   auto winner = co_await boost::capy::when_any(
      resolver.run(), [](Task<tally> lookups) -> c_ares_async::IoTask<tally> {
         auto result = co_await std::move(lookups);
         co_return {c_ares_async::error_code(), result};
      }(std::move(lookups)));

   if (winner.index() != 2)
      co_return tally{};

   co_return std::get<2>(winner);
}

//
// Runs 'context' on 'threads' threads until it runs out of work, which is once every coroutine
// started on it is through and every resolver made on it is gone. False where that takes longer
// than 'limit'.
//
template <typename Context>
[[nodiscard]] bool run(Context& context, std::chrono::seconds limit = std::chrono::seconds(30))
{
   std::vector<std::thread> pool;
   for (int i = 0; i < threads; ++i)
      pool.emplace_back([&] { context.run_for(limit); });

   for (auto& thread : pool)
      thread.join();

   return context.stopped();
}

} // namespace

// --------------------------------------------------------------------------------------------------

//
// The DNS server has a context and a thread of its own, and is asked over UDP or over TLS,
// whichever the test is for -- or over QUIC or HTTPS, where the library has them. Those are
// anyhttp's server, which is on the server's context as well, which is Asio's: through anyhttp's
// asio_executor, whichever loop the resolvers are on.
//
class Threads : public testing::TestWithParam<transport>
{
protected:
   void SetUp() override
   {
      for (int i = 0; i < names; ++i)
      {
         server.add_address(host(i), address(i));
         server.add_https(host(i), 1, ".", {{ARES_SVCB_PARAM_ALPN, {2, 'h', '3'}}});
      }

      //
      // Without verifying the server's certificate, which would take a trust store of its own:
      // what is to be seen here is the TLS sessions of many sockets on many threads.
      //
      static const auto certificate = make_test_certificate("dns.example.test");
      servers = server.address();
      switch (GetParam())
      {
      case transport::tls:
         server.use_tls(certificate);
         tls = {.enabled = true, .verify = false};
         break;
#if C_ARES_ASYNC_ANYHTTP
      case transport::quic:
         server.use_quic(anyhttp::asio_executor(server_context.get_executor()), certificate);
         tls = {.enabled = true, .quic = true, .verify = false};
         servers = server.quic_address();
         break;
      case transport::https:
         server.use_https(anyhttp::asio_executor(server_context.get_executor()), certificate);
         tls = {.enabled = true, .https = true, .verify = false};
         servers = server.https_address();
         break;
#endif
      default:
         break;
      }

      //
      // Nothing may be asked of the server once its thread runs, as that would race it.
      server_thread = std::thread([this] { server_context.run_for(std::chrono::seconds(60)); });
   }

   void TearDown() override { stop_server(); }

   //
   // Stops the server's thread, after which the server can be asked what it was asked.
   //
   // anyhttp's side of it is shut down instead, on its own thread, and the context left to run
   // out of work: stopped with QUIC connections that are still closing, it would not free what
   // anyhttp holds on to, see quic_test.cpp.
   //
   void stop_server()
   {
      if (!server_thread.joinable())
         return;

#if C_ARES_ASYNC_ANYHTTP
      if (GetParam() == transport::quic || GetParam() == transport::https)
         boost::asio::post(server_context, [this] { server.shutdown(); });
      else
#endif
         server_context.stop();

      server_thread.join();
      EXPECT_TRUE(server_context.stopped()) << "the server was still running after 60s";
   }

   //
   // What every test expects in the end: all the names resolved, on the transport of the test,
   // and nothing resumed or done anywhere but on the executor it belongs on.
   //
   void expect_all_resolved(const tally& total)
   {
      EXPECT_EQ(total.resolved, names);
      EXPECT_EQ(total.elsewhere, 0);

      EXPECT_GT(messages, 0);
      EXPECT_EQ(messages_elsewhere, 0);

      stop_server();
      EXPECT_EQ(server.count(GetParam()), server.queries().size());
   }

   //
   // A logger for a resolver on 'executor', which counts the messages and those that were not
   // logged from inside the executor. The resolver logs from wherever it is at work, in its socket
   // and timer callbacks as well as in what its callers call, so this is where a test sees that.
   //
   template <typename Executor>
   c_ares_async::log_function logger(Executor executor)
   {
      return [this, executor](c_ares_async::log_level, std::string_view) {
         ++messages;
         if (!executor.running_in_this_thread())
            ++messages_elsewhere;
      };
   }

   //
   // Makes a resolver on 'executor', has it look up 'count' names from 'first' on, and destroys it
   // again, all of it in a coroutine that runs on 'executor', too.
   //
   template <typename Executor>
   Task<tally> make_and_use(Executor executor, int first, int count)
   {
      c_ares_async::resolver resolver(backend_for(executor), tls);
      if (resolver.set_servers(servers))
         co_return tally{};

      resolver.set_logger(logger(executor));
      co_return co_await next_to_run(resolver, look_up(resolver, executor, first, count));
   }

   c_ares_async::tls_options tls;
   std::string servers;

   std::atomic<int> messages = 0;
   std::atomic<int> messages_elsewhere = 0;

   boost::asio::io_context server_context;
   fake_dns_server server{server_context.get_executor()};
   std::thread server_thread;
};

INSTANTIATE_TEST_SUITE_P(Transports, Threads,
                         testing::Values(transport::udp, transport::tls
#if C_ARES_ASYNC_ANYHTTP
                                         ,
                                         transport::quic, transport::https
#endif
                                         ),
                         [](const testing::TestParamInfo<transport>& info) {
                            switch (info.param)
                            {
                            case transport::tls:
                               return "OverTls";
                            case transport::quic:
                               return "OverQuic";
                            case transport::https:
                               return "OverHttps";
                            default:
                               return "OverUdp";
                            }
                         });

// --------------------------------------------------------------------------------------------------

TEST_P(Threads, ShareOneResolverThroughAStrand)
{
   on_the_tests_loop([&]<typename Context>(std::type_identity<Context>) {
      //
      // One resolver on a strand of a context that four threads run, made before the threads start.
      // Eight coroutines on that strand have their lookups in flight at the same time, and the last
      // one through joins the resolver and destroys it, in the strand as well. On Corosio it is
      // launched for that, as none of the eight is the one to run it next to its lookups.
      //
      Context context;
      const auto strand = make_strand(context);

      auto resolver = std::make_unique<c_ares_async::resolver>(backend_for(strand), tls);
      ASSERT_FALSE(resolver->set_servers(servers));
      resolver->set_logger(logger(strand));
      resolver->launch();

      constexpr int workers = 8;
      int running = workers; // only ever touched in the strand

      const auto worker = [&](int first, int count) -> Task<tally> {
         const auto result = co_await look_up(*resolver, strand, first, count);
         if (--running == 0)
         {
            co_await resolver->join();
            resolver.reset();
         }

         co_return result;
      };

      std::vector<std::future<tally>> results;
      for (int i = 0; i < workers; ++i)
         results.push_back(spawn(strand, worker(i * names / workers, names / workers)));

      ASSERT_TRUE(run(context));

      tally total;
      for (auto& result : results)
         total += result.get();

      EXPECT_EQ(resolver, nullptr);
      expect_all_resolved(total);
   });
}

TEST_P(Threads, UseManyResolversOnOneContextAtOnce)
{
   on_the_tests_loop([&]<typename Context>(std::type_identity<Context>) {
      //
      // Sixteen resolvers on a context that four threads run, each on a strand of its own and made,
      // used and destroyed in a coroutine there. So they are made and destroyed on different
      // threads at the same time as well, which is where c-ares' library initialization would race,
      // had the resolver any part in it.
      //
      Context context;

      constexpr int resolvers = 16;
      std::vector<std::future<tally>> results;
      for (int i = 0; i < resolvers; ++i)
      {
         const auto strand = make_strand(context);
         results.push_back(
            spawn(strand, make_and_use(strand, i * names / resolvers, names / resolvers)));
      }

      ASSERT_TRUE(run(context));

      tally total;
      for (auto& result : results)
         total += result.get();

      expect_all_resolved(total);
   });
}

TEST_P(Threads, UseAResolverEachOnContextsOfTheirOwn)
{
   on_the_tests_loop([&]<typename Context>(std::type_identity<Context>) {
      //
      // The other way of putting threads to work: a context for every thread, run by that thread
      // alone, with a resolver of its own. Nothing needs a strand here.
      //
      std::vector<std::optional<tally>> results(threads);

      std::vector<std::thread> pool;
      for (int i = 0; i < threads; ++i)
         pool.emplace_back([&, i] {
            Context context;
            auto result =
               spawn(context.get_executor(),
                     make_and_use(context.get_executor(), i * names / threads, names / threads));

            context.run_for(std::chrono::seconds(30));
            if (!context.stopped())
               return;

            try
            {
               results[i] = result.get();
            }
            catch (const std::exception& error)
            {
               ADD_FAILURE() << error.what();
            }
         });

      for (auto& thread : pool)
         thread.join();

      tally total;
      for (const auto& result : results)
      {
         ASSERT_TRUE(result.has_value()) << "a context did not run out of work in time";
         total += *result;
      }

      expect_all_resolved(total);
   });
}
