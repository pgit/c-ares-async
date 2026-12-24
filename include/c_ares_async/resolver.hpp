// Copyright (c) 2026 Peter Eisenlohr
// SPDX-License-Identifier: BSL-1.0

#pragma once

#include <c_ares_async/error.hpp>
#include <c_ares_async/https_record.hpp>
#include <c_ares_async/io_backend.hpp>
#include <c_ares_async/logging.hpp>
#include <c_ares_async/tls_options.hpp>
#include <c_ares_async/types.hpp>

#include <boost/capy/ex/coro_chain.hpp>
#include <boost/capy/ex/strand.hpp>
#include <boost/capy/ex/work.hpp>

#include <coroutine>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

/** Name resolution with c-ares, as coroutines. */
namespace c_ares_async
{

namespace detail
{

//
// A strand, as something that capy::any_executor takes. It takes any executor but a capy::strand:
// Capy rules those out so that a strand<any_executor> can be made (7676188), which leaves a
// resolver nothing to keep a strand in. This is the strand under another type, and forwards
// everything to it.
//
template <typename Strand>
struct StrandExecutor
{
   Strand strand;

   auto& context() const noexcept { return strand.context(); }
   void on_work_started() const noexcept { strand.on_work_started(); }
   void on_work_finished() const noexcept { strand.on_work_finished(); }
   std::coroutine_handle<> dispatch(boost::capy::coro_chain&& c) const
   {
      return strand.dispatch(std::move(c));
   }
   void post(boost::capy::work_item&& w) const { strand.post(std::move(w)); }

   bool operator==(const StrandExecutor&) const noexcept = default;
};

} // namespace detail

// --------------------------------------------------------------------------------------------------

/** Resolves host names with c-ares, in coroutines.

    A resolver has one c-ares channel and drives it from the executor it was
    given. There is no thread behind it and nothing blocks: c-ares says which
    sockets it wants watched, the resolver waits for them on its event loop,
    and c-ares is told when one of them is ready.

    Any number of operations may be pending at a time. c-ares keeps the
    queries apart, over UDP as well as on the one connection that TCP or TLS
    take.

    @par The event loop
    The interface is coroutines of Capy's. What they wait on is up to the
    @ref io_backend that the resolver is made with: the event loop of
    Corosio, which is what a resolver that is given an executor uses, or
    that of Asio, with @ref make_asio_backend. From a program that is
    Asio's, @ref capy_spawn makes an operation of Asio's out of each of the
    coroutines, which takes any completion token.

    @par run()
    The resolver starts nothing of its own. Its sockets and its timeouts are
    waited for in @ref run, which runs next to the lookups, under
    `boost::capy::when_any`, and is through before the resolver goes.
    Nothing is received without it. Where there is no coroutine to run it
    in, @ref launch starts it on its own, and @ref join waits for it before
    the resolver goes.

    @par Thread safety
    Distinct objects: safe. Shared objects: unsafe. A resolver also works
    on its own, when one of its sockets is ready or its timer expires, and
    does so on its executor, in @ref run. Where the context runs on more
    than one thread, make that executor a strand, and use the resolver from
    inside that strand only: start lookups from a coroutine on it, cancel
    them from there, configure and destroy the resolver there. The resolver
    takes a `capy::strand` with a constructor of its own. The resolver does
    not call `ares_library_init()` or `ares_library_cleanup()`, which are
    not thread safe. See `doc/programmers-guide.rst`.

    @par Cancellation
    Both lookups are cancelled by the `std::stop_token` of the coroutine
    that awaits them, and then complete with @ref errors::canceled. But
    c-ares has no handle for a single request, so cancelling one operation
    cancels every operation that is pending on the resolver.

    @par Lifetime
    Destroying the resolver completes what is pending with
    @ref errors::canceled as well. The coroutines are not resumed from the
    destructor but by their executors, so the context has to run once more
    for them to be.

    @par Example
    @code
    c_ares_async::Task<void> lookup(std::string host)
    {
       c_ares_async::resolver resolver(co_await boost::capy::this_coro::executor);

       auto work = [&]() -> c_ares_async::IoTask<> {
          auto [ec, endpoints] = co_await resolver.resolve(host, "443");
          for (const auto& endpoint : endpoints)
             std::cout << endpoint.address() << '\n';
          co_return {};
       };

       co_await boost::capy::when_any(resolver.run(), work());
    }
    @endcode

    The same in a coroutine of Asio's:

    @code
    boost::asio::awaitable<void> lookup(std::string host)
    {
       auto executor = co_await boost::asio::this_coro::executor;

       c_ares_async::resolver resolver(c_ares_async::make_asio_backend(executor));
       resolver.launch();

       auto [ec, endpoints] =
          co_await c_ares_async::capy_spawn(executor)(resolver.resolve(host, "443"));
       for (const auto& endpoint : endpoints)
          std::cout << endpoint.address() << '\n';

       co_await c_ares_async::capy_spawn(executor)(resolver.join());
    }
    @endcode
 */
class resolver
{
public:
   /** The type of the executor that a resolver runs on. */
   using executor_type = Executor;

   /** What @ref resolve comes back with: the endpoints of the host, best
       first.
    */
   using results_type = std::vector<TcpEndpoint>;

   /** What @ref resolve_https comes back with: the records of the host, in
       no particular order.
    */
   using https_results_type = std::vector<https_record>;

   /** Makes a resolver that runs on `executor`, and waits on the event loop
       of Corosio.

       Which servers to ask, which domains to search and the rest of the
       configuration are those of the system, found the way c-ares finds
       them: in `/etc/resolv.conf` and what goes with it.

       With `tls.enabled`, every query goes out over DNS over TLS instead of
       UDP or TCP in the clear, and the servers are asked on port 853. With
       `tls.quic` as well, it is DNS over QUIC instead, on the same port, and
       with `tls.https`, DNS over HTTPS, on port 443.

       @param executor Runs everything the resolver does. One of a
       `boost::corosio::io_context`, or a strand on it.

       @param tls Whether to use DNS over TLS, and how.

       @par Exceptions
       @ref system_error where c-ares cannot be set up, with its status code
       as @ref make_ares_error makes it, and `std::runtime_error` where the
       TLS library cannot. @ref system_error with
       `errc::operation_not_supported` for `tls.quic` or `tls.https` where
       the library is built without anyhttp, and with `errc::invalid_argument`
       for both of them at once. @ref system_error with the error of `open()`
       where `tls.keylog_file` cannot be opened for writing.
    */
   explicit resolver(executor_type executor, const tls_options& tls = {});

   /** Makes a resolver that waits on the event loop of `backend`, and runs on
       its executor: @ref make_corosio_backend makes one for Corosio, which is
       what the constructor that takes an executor uses, and
       @ref make_asio_backend one for Asio.

       @param backend The event loop.

       @param tls Whether to use DNS over TLS, and how. DNS over QUIC and DNS
       over HTTPS are there on the backends of @ref make_corosio_backend and
       @ref make_asio_backend, and fail with
       `errc::operation_not_supported` on any other.

       @par Exceptions
       As for the constructor that takes an executor.
    */
   explicit resolver(std::unique_ptr<io_backend> backend, const tls_options& tls = {});

   /** Makes a resolver that runs on `strand`, and waits on the event loop of
       Corosio.

       `boost::capy::any_executor`, which is the executor_type, takes no
       `boost::capy::strand`, so there is a constructor for one.

       @param strand A strand on a `boost::corosio::io_context`.

       @param tls Whether to use DNS over TLS, and how.

       @par Exceptions
       As for the constructor that takes an executor.
    */
   template <typename Ex>
   explicit resolver(boost::capy::strand<Ex> strand, const tls_options& tls = {})
      : resolver(executor_type(detail::StrandExecutor<boost::capy::strand<Ex>>{std::move(strand)}),
                 tls)
   {
   }

   /** Completes every pending operation with @ref errors::canceled and
       closes the sockets.
    */
   ~resolver();

   //
   // A resolver stays where it was made: a moved-from one would still be the 'this' that the
   // socket state callback of its channel points at. Spelled out rather than left out, so that
   // whoever tries it reads it here.
   //
   resolver(const resolver&) = delete;
   resolver& operator=(const resolver&) = delete;
   resolver(resolver&&) = delete;
   resolver& operator=(resolver&&) = delete;

   /** Returns the executor that the resolver was made with.

       @return The executor.
    */
   const executor_type& get_executor() const noexcept;

   /** Replaces the servers that the resolver asks.

       The list is one that `ares_set_servers_csv()` takes: addresses
       separated by commas, each with or without a port, as in "192.0.2.1",
       "192.0.2.1:5353" or "[2001:db8::1]:5353". An address without a port is
       asked on port 53, on port 853 over TLS and QUIC, and on port 443
       over HTTPS.

       A server has to be given by its address. A resolver that is to ask a
       server it only has the name of needs that name resolved first, by
       another resolver.

       @param servers The list. An empty one changes nothing.

       @return An error if the list cannot be made sense of, in which case
       the resolver keeps the servers it had.
    */
   error_code set_servers(std::string_view servers);

   /** Sends the queries from `address`.

       There is an address to send from for each family, as there is in
       c-ares, which takes them with `ares_set_local_ip4()` and
       `ares_set_local_ip6()`: this sets the one of the family of `address`,
       and the servers of that family are asked from there. Those of the
       other family are not affected. The unspecified address, "0.0.0.0" or
       "::", has the system choose again, by its routes, which is how a
       resolver starts out.

       It is the same over every transport. A socket of c-ares' is bound to
       the address before it connects, for DNS over QUIC the UDP socket of
       the connection is, and for DNS over HTTPS its TCP socket.

       It holds for the sockets that are made from here on. A connection
       that TCP, TLS, QUIC or HTTPS have up already goes on sending from
       where it did, so this is for before the first lookup, as
       @ref set_servers is.

       @par Errors
       There are none here. A socket cannot be bound to an address that is
       not one of the host's, and the lookups fail then, with
       `ARES_ECONNREFUSED`, as for a server that cannot be reached.

       @param address The address, of either family.
    */
   void set_local_address(const IpAddress& address);

   /** Has `logger` called with every message from here on.

       The messages come from inside the operations of the resolver, so
       `logger` is called on a thread that runs the executor. It should come
       back quickly, and must not destroy the resolver.

       @param logger Receives the messages. An empty function turns them off
       again, which is how a resolver starts out.
    */
   void set_logger(log_function logger);

   /** Resolves a host name to the endpoints of a service.

       Looks up the addresses of `host`, of both families, the way
       `ares_getaddrinfo()` does for a stream socket: `/etc/hosts` and the
       search domains are taken into account, and the endpoints come sorted,
       the one to try first in front. An address in place of the name is
       taken as it is, without a query.

       @par Errors
       Any of the c-ares status codes, as @ref make_ares_error makes them --
       `ARES_ENOTFOUND` for a name that does not exist and `ARES_ETIMEOUT`
       for servers that do not answer among them -- or @ref errors::canceled.

       @param host The name to resolve, or an address.

       @param service The port of every endpoint, by its number or by the
       name it has in `/etc/services`. Empty for port 0, which is also what a
       name that is not in there comes to -- that is no error.

       @return The error and the endpoints.
    */
   IoTask<results_type> resolve(std::string host, std::string service);

   /** Resolves the HTTPS records (RFC 9460) of a host name.

       Asks for the records of type HTTPS that `host` has, search domains and
       all, the way @ref resolve asks for addresses. It is a question of its
       own, so the two can be asked at the same time.

       @par Errors
       As for @ref resolve. A name that has no such record completes with
       `ARES_ENODATA`, which is the common case rather than a problem.

       @param host The name to resolve.

       @return The error and the records.
    */
   IoTask<https_results_type> resolve_https(std::string host);

   /** Does the work of the resolver that no lookup is waiting for, for as
       long as it is not stopped.

       A lookup sends its queries, but the waiting -- for the sockets of
       c-ares to become ready, and for its timeouts -- is done here, in the
       coroutine that awaits this: the resolver starts nothing of its own.
       Without it, nothing is ever received, and a lookup waits until it is
       stopped.

       It is meant to run next to the work that does the lookups, as part of
       the same coroutine, which `boost::capy::when_any` does: the work wins
       once it is done, that stops this, and the two are through before the
       coroutine goes on -- and before the resolver goes.

       @code
       c_ares_async::Task<void> lookup(std::string host)
       {
          c_ares_async::resolver resolver(co_await boost::capy::this_coro::executor);

          auto work = [&]() -> c_ares_async::IoTask<> {
             auto [ec, endpoints] = co_await resolver.resolve(host, "443");
             for (const auto& endpoint : endpoints)
                std::cout << endpoint << '\n';
             co_return {}; // done, whatever came of it: stops run()
          };

          co_await boost::capy::when_any(resolver.run(), work());
       }
       @endcode

       `when_any` takes only a branch that comes back without an error for
       a winner, and stops nothing for one that does not. The work has to
       come back without one once it is done, the way it does above, or
       this goes on, and `when_any` with it.

       There is one at a time, whether it is awaited here or started by
       @ref launch. It may be started again once it is done.

       @par Cancellation
       It comes back once its stop token is triggered, and fails what is
       still pending with @ref errors::canceled on the way, as there is
       nothing to complete it otherwise. With DNS over QUIC or HTTPS, it ends
       the connections, too, and comes back once they are over: the orderly
       way, which waits for the server as long as anyhttp lets it. The next
       run makes new ones, as they are needed.

       @par Exceptions
       `std::logic_error` where it is running already.

       @return @ref errors::canceled, once it is stopped.
    */
   IoTask<> run();

   /** Starts @ref run on its own, on the executor of the resolver, for where
       there is no coroutine to run it in next to the lookups.

       Whatever starts it has to @ref join it before the resolver goes: a
       resolver that is destroyed while it is launched ends the program with
       `std::terminate`, as a `std::thread` does that is still joinable --
       @ref run would go on with a resolver that is not there any more. So
       the executor has to be there until then as well, which one of an
       `io_context` or a strand on it is.

       @code
       resolver.launch();
       auto [ec, endpoints] = co_await resolver.resolve(host, "443");
       co_await resolver.join();
       @endcode

       @par Exceptions
       `std::logic_error` where it is launched already, and not joined.
    */
   void launch();

   /** Stops what @ref launch started, and waits until it is through: what
       was pending then has failed with @ref errors::canceled, and nothing
       of the resolver's is left running.

       It is not stopped itself, by the stop token of whoever awaits it: what
       it waits for is the end of what it has stopped, which does not take
       long -- but for the connections of DNS over QUIC or HTTPS, which end
       the orderly way, see @ref run. Nothing to wait for where nothing is
       launched. The resolver may be launched again afterwards.

       @par Exceptions
       What @ref run threw, if anything.

       @return Nothing, once it is through.
    */
   Task<void> join();

private:
   class impl;
   std::unique_ptr<impl> m_impl;
};

} // namespace c_ares_async
