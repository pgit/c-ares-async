// Copyright (c) 2026 Peter Eisenlohr
// SPDX-License-Identifier: BSL-1.0

#pragma once

#include <c_ares_async/detail/anyhttp_transport.hpp>
#include <c_ares_async/detail/event_loop.hpp>
#include <c_ares_async/detail/log.hpp>
#include <c_ares_async/detail/server_list.hpp>
#include <c_ares_async/detail/socket_functions.hpp>
#include <c_ares_async/detail/tls_transport.hpp>
#include <c_ares_async/resolver.hpp> // NOLINT(misc-header-include-cycle)

#include <netinet/in.h>
#include <sys/socket.h>

#if C_ARES_ASYNC_COROSIO
#include <boost/capy/ex/this_coro.hpp>
#include <boost/capy/when_any.hpp>

#include <c_ares_async/ext/corosio/io_backend.hpp>
#if C_ARES_ASYNC_ANYHTTP
#include <boost/corosio/io_context.hpp>
#endif
#endif

#include <array>
#include <chrono>
#include <cstring>
#include <exception>
#include <format>
#include <memory>
#include <optional>
#include <stdexcept>
#include <stop_token>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

namespace c_ares_async::inline C_ARES_ASYNC_RUNTIME
{

// --------------------------------------------------------------------------------------------------

#if C_ARES_ASYNC_COROSIO && C_ARES_ASYNC_ANYHTTP
namespace detail
{

//
// A socket of DNS over QUIC's or HTTPS's, as the same interface that one of the system's has.
//
class anyhttp_descriptor final : public io_descriptor
{
public:
   explicit anyhttp_descriptor(anyhttp_transport::descriptor descriptor) noexcept
      : m_descriptor(std::move(descriptor))
   {
   }

   Task<error_code> wait(wait_type type) override { return m_descriptor.wait(type); }
   void detach() override { m_descriptor.detach(); }
   bool is_open() const noexcept override { return m_descriptor.is_open(); }

private:
   anyhttp_transport::descriptor m_descriptor;
};

} // namespace detail
#endif

//
// One socket c-ares has opened. The event loop is only used to wait for readiness on it -- the
// socket itself belongs to c-ares, which is why the descriptor is detached again, never closed.
//
// One of DNS over QUIC's or HTTPS's is no socket of the system's, and says itself when it is
// ready: it is waited on with a descriptor of the transport's, which has the same three calls, see
// detail/anyhttp_transport.hpp.
//
struct resolver::socket_watch
{
#if C_ARES_ASYNC_COROSIO
   socket_watch(std::unique_ptr<io_descriptor> descriptor, ares_socket_t fd)
      : fd(fd), descriptor(std::move(descriptor))
   {
   }

   bool is_open() const { return descriptor->is_open(); }
   void detach() { descriptor->detach(); }
   Task<error_code> wait(wait_type type) const { return descriptor->wait(type); }
#else
#if C_ARES_ASYNC_ANYHTTP
   using descriptor_type = std::variant<detail::Descriptor, detail::anyhttp_transport::descriptor>;

   socket_watch(detail::anyhttp_transport::descriptor bridge, ares_socket_t fd)
      : fd(fd),
        descriptor(std::in_place_type<detail::anyhttp_transport::descriptor>, std::move(bridge))
   {
   }
#else
   using descriptor_type = std::variant<detail::Descriptor>;
#endif

   socket_watch(const Executor& executor, ares_socket_t fd)
      : fd(fd), descriptor(std::in_place_type<detail::Descriptor>, executor, fd)
   {
   }

   bool is_open() const
   {
      return std::visit([](const auto& descriptor) { return descriptor.is_open(); }, descriptor);
   }

   void detach()
   {
      std::visit([](auto& descriptor) { descriptor.detach(); }, descriptor);
   }

   template <typename F>
   void wait(detail::wait_type type, F&& on_ready)
   {
      std::visit([&](auto& descriptor) { descriptor.wait(type, std::forward<F>(on_ready)); },
                 descriptor);
   }
#endif

   //
   // Which way to wait, reading and writing: what c-ares asked for, unless there is a TLS
   // handshake in flight. While there is, the socket is ours, not c-ares'. Waiting on what c-ares
   // asked for would be wrong in both directions: a handshake that wants to read gets starved,
   // and one that wants to read while c-ares waits for writability spins, because a connected
   // socket is writable almost all of the time.
   //
   std::pair<bool, bool> interest() const
   {
      using interest = detail::tls_transport::interest;
      if (tls_interest != interest::none)
         return {tls_interest == interest::read, tls_interest == interest::write};

      return {want_read, want_write};
   }

   ares_socket_t fd;
#if C_ARES_ASYNC_COROSIO
   std::unique_ptr<io_descriptor> descriptor;
#else
   descriptor_type descriptor;
#endif

   bool want_read = false; // what c-ares is interested in
   bool want_write = false; //
   bool waiting_read = false; // what we have handed to the event loop
   bool waiting_write = false; //

   // what the TLS handshake is interested in, which overrides c-ares until there is a session
   detail::tls_transport::interest tls_interest = detail::tls_transport::interest::none;
};

// --------------------------------------------------------------------------------------------------

namespace detail
{

//
// A single ares_getaddrinfo() request, kept alive until its callback fires.
//
struct resolve_request
{
   Executor executor;
   const log_function& logger;
   detail::Completion<resolver::resolve_signature> handler;
};

//
// The same, for a single ares_search_dnsrec() request.
//
struct https_request
{
   Executor executor;
   const log_function& logger;
   detail::Completion<resolver::https_signature> handler;
};

//
// Renders one SvcParam value. c-ares hands these over as opaque bytes and tells us, through
// ares_dns_opt_get_datatype(), which of the RFC 9460 wire formats to read them as.
//
inline std::string to_text(unsigned short param, ares_dns_opt_datatype_t datatype,
                           const unsigned char* value, size_t length)
{
   switch (datatype)
   {
   case ARES_OPT_DATATYPE_NONE:
      return {}; // a key that is its own value, like "no-default-alpn"

   case ARES_OPT_DATATYPE_STR_LIST:
   {
      //
      // "alpn" and friends: each string prefixed with a single octet holding its length.
      //
      std::string result;
      for (size_t i = 0; i < length;)
      {
         const size_t size = value[i++];
         if (i + size > length)
            break;

         if (!result.empty())
            result += ',';
         result.append(reinterpret_cast<const char*>(value + i), size);
         i += size;
      }

      return result;
   }

   case ARES_OPT_DATATYPE_U16:
      return length < 2 ? std::string() : std::format("{}", (value[0] << 8) | value[1]);

   case ARES_OPT_DATATYPE_U16_LIST:
   {
      //
      // "mandatory" is the only SvcParam built this way, and what it lists is other SvcParam
      // keys -- by number on the wire, but by name anywhere a person is going to read them.
      //
      std::string result;
      for (size_t i = 0; i + 2 <= length; i += 2)
      {
         const auto key = static_cast<unsigned short>((value[i] << 8) | value[i + 1]);
         const auto* name = param == ARES_SVCB_PARAM_MANDATORY
                               ? ares_dns_opt_get_name(ARES_RR_HTTPS_PARAMS, key)
                               : nullptr;

         if (!result.empty())
            result += ',';
         result += name ? name : std::format("{}", key);
      }

      return result;
   }

   case ARES_OPT_DATATYPE_INADDR4_LIST:
   {
      std::string result;
      for (size_t i = 0; i + 4 <= length; i += 4)
      {
         std::array<unsigned char, 4> bytes;
         std::memcpy(bytes.data(), value + i, bytes.size());
         if (!result.empty())
            result += ',';
         result += detail::address_text(bytes);
      }

      return result;
   }

   case ARES_OPT_DATATYPE_INADDR6_LIST:
   {
      std::string result;
      for (size_t i = 0; i + 16 <= length; i += 16)
      {
         std::array<unsigned char, 16> bytes;
         std::memcpy(bytes.data(), value + i, bytes.size());
         if (!result.empty())
            result += ',';
         result += detail::address_text(bytes);
      }

      return result;
   }

   default:
   {
      //
      // "ech" and anything defined after this was written: show it rather than drop it.
      //
      std::string result;
      for (size_t i = 0; i < length; ++i)
         result += std::format("{:02x}", value[i]);

      return result;
   }
   }
}

//
// Renders SvcParam 'index' of 'rr' as "key" or "key=value".
//
inline std::string to_text(const ares_dns_rr_t* rr, size_t index)
{
   const unsigned char* value = nullptr;
   size_t length = 0;

   const auto param = ares_dns_rr_get_opt(rr, ARES_RR_HTTPS_PARAMS, index, &value, &length);
   if (param == 65535) // c-ares' way of saying it did not like the question
      return {};

   const auto* name = ares_dns_opt_get_name(ARES_RR_HTTPS_PARAMS, param);
   const auto key = name ? std::string(name) : std::format("key{}", param);

   const auto text =
      value ? to_text(param, ares_dns_opt_get_datatype(ARES_RR_HTTPS_PARAMS, param), value, length)
            : std::string();

   return text.empty() ? key : std::format("{}={}", key, text);
}

inline void https_callback(void* arg, ares_status_t status, size_t timeouts,
                           const ares_dns_record_t* dnsrec)
{
   std::unique_ptr<https_request> request(static_cast<https_request*>(arg));
   detail::log_debug(request->logger, "ares_search_dnsrec: {} ({} timeout(s))",
                     ares_strerror(static_cast<int>(status)), timeouts);

   const auto ec = (status == ARES_ECANCELLED || status == ARES_EDESTRUCTION)
                      ? errors::canceled
                      : make_ares_error(static_cast<int>(status));

   detail::clear_on_cancel(request->handler);

   resolver::https_results_type records;
   if (dnsrec && status == ARES_SUCCESS)
   {
      const auto count = ares_dns_record_rr_cnt(dnsrec, ARES_SECTION_ANSWER);
      for (size_t i = 0; i < count; ++i)
      {
         const auto* rr = ares_dns_record_rr_get_const(dnsrec, ARES_SECTION_ANSWER, i);

         //
         // The answer section also carries whatever CNAMEs led here, which are not ours.
         //
         if (!rr || ares_dns_rr_get_type(rr) != ARES_REC_TYPE_HTTPS)
            continue;

         https_record record;
         record.priority = ares_dns_rr_get_u16(rr, ARES_RR_HTTPS_PRIORITY);
         if (const auto* target = ares_dns_rr_get_str(rr, ARES_RR_HTTPS_TARGET))
            record.target = target;

         const auto params = ares_dns_rr_get_opt_cnt(rr, ARES_RR_HTTPS_PARAMS);
         for (size_t param = 0; param < params; ++param)
            if (auto text = to_text(rr, param); !text.empty())
               record.params.push_back(std::move(text));

         records.push_back(std::move(record));
      }
   }

   detail::complete(std::move(request->handler), request->executor, ec, std::move(records));
}

inline void addrinfo_callback(void* arg, int status, int timeouts, ares_addrinfo* result)
{
   std::unique_ptr<resolve_request> request(static_cast<resolve_request*>(arg));
   detail::log_debug(request->logger, "ares_getaddrinfo: {} ({} timeout(s))", ares_strerror(status),
                     timeouts);

   //
   // Report the c-ares way of being cancelled as errors::canceled, which compares equal to
   // errc::operation_canceled, as any other cancelled operation of the runtime does.
   //
   const auto ec = (status == ARES_ECANCELLED || status == ARES_EDESTRUCTION)
                      ? errors::canceled
                      : make_ares_error(status);

   detail::clear_on_cancel(request->handler);

   resolver::results_type endpoints;
   if (result)
   {
      for (const auto* node = result->nodes; node; node = node->ai_next)
         if (auto endpoint = detail::make_endpoint(node->ai_addr, node->ai_addrlen))
            endpoints.push_back(*endpoint);

      ares_freeaddrinfo(result);
   }

   //
   // c-ares calls us from inside ares_getaddrinfo() or ares_process_fds(), which may well be a
   // synchronous completion -- complete later to stay clear of the "never invoke the handler
   // inline" rule.
   //
   detail::complete(std::move(request->handler), request->executor, ec, std::move(endpoints));
}

} // namespace detail

// --------------------------------------------------------------------------------------------------

#if C_ARES_ASYNC_COROSIO
inline resolver::resolver(executor_type executor, const tls_options& tls)
   : resolver(make_corosio_backend(std::move(executor)), tls)
{
}

inline resolver::resolver(std::unique_ptr<io_backend> backend, const tls_options& tls)
   : m_backend(std::move(backend)), m_executor(m_backend->get_executor())
#else
inline resolver::resolver(executor_type executor, const tls_options& tls)
   : m_executor(std::move(executor)), m_timer(std::make_unique<detail::Timer>(m_executor))
#endif
{
   //
   // No ares_library_init() in here, and no ares_library_cleanup() in the destructor. Neither is
   // thread safe: they are for the program to call, before it starts any other thread and once it
   // has ended them all. Called for every resolver, they would race wherever resolvers are made or
   // destroyed on more than one thread at a time. c-ares does without them anywhere but on
   // Windows, see https://linux.die.net/man/3/ares_library_init.
   //

   //
   // The socket state callback is what makes this work without c-ares' own event thread: it tells
   // us which sockets to watch and for what.
   //
   ares_options options{};
   options.sock_state_cb = &resolver::socket_state_callback;
   options.sock_state_cb_data = this;

   int optmask = ARES_OPT_SOCK_STATE_CB;

   //
   // DNS over TLS is DNS over TCP with a TLS session under it, so UDP is off the table
   // (ARES_FLAG_USEVC). Keeping the connection up once the queries drain is worth a lot more here
   // than it is for plain TCP: it is a handshake per name otherwise. DNS over QUIC and DNS over
   // HTTPS are DNS over TCP as far as c-ares is concerned, see anyhttp_transport.hpp, so the same
   // goes for those.
   //
   if (tls.enabled)
   {
      options.flags = ARES_FLAG_USEVC | ARES_FLAG_STAYOPEN;
      optmask |= ARES_OPT_FLAGS;
   }

   //
   // From here on there is something to give back if the rest does not work out, and no
   // destructor to do it: that one is for objects that were constructed.
   //
   try
   {
      if (int status = ares_init_options(&m_channel, &options, optmask); status != ARES_SUCCESS)
         throw system_error(make_ares_error(status), "ares_init_options");

      if (tls.enabled && tls.quic && tls.https)
      {
         throw system_error(make_error_code(errc::invalid_argument),
                            "DNS over QUIC and DNS over HTTPS at once");
      }
      else if (tls.enabled && (tls.quic || tls.https))
      {
#if C_ARES_ASYNC_ANYHTTP
#if C_ARES_ASYNC_COROSIO
         //
         // anyhttp makes its sockets and timers itself, and is built for Corosio here.
         //
         if (!m_executor.context().template target<boost::corosio::io_context>())
            throw system_error(make_error_code(errc::operation_not_supported),
                               "DNS over QUIC and DNS over HTTPS need Corosio's event loop");
#endif
         m_anyhttp = std::make_shared<detail::anyhttp_transport>(m_executor, tls, m_logger);
         m_anyhttp->install(m_channel); // before the channel has had a chance to open anything

         //
         // RFC 9250, section 4.1.1: UDP port 853, which is the port of DNS over TLS as well. RFC
         // 8484 has no port of its own: it is HTTPS, on 443.
         //
         m_port = tls.https ? 443 : 853;
         if (auto status = detail::set_port(m_channel, m_port); status != ARES_SUCCESS)
            throw system_error(make_ares_error(static_cast<int>(status)), "ares_set_servers_csv");
#else
         throw system_error(make_error_code(errc::operation_not_supported),
                            tls.https ? "DNS over HTTPS is not built in, see C_ARES_ASYNC_ANYHTTP"
                                      : "DNS over QUIC is not built in, see C_ARES_ASYNC_ANYHTTP");
#endif
      }
      else if (tls.enabled)
      {
         m_tls = std::make_unique<detail::tls_transport>(tls, m_logger);
         m_tls->install(m_channel); // before the channel has had a chance to open anything

         //
         // Nothing listens for DNS over TLS on port 53, which is where the servers that c-ares
         // found in /etc/resolv.conf are. Port 853 is where the same servers would.
         //
         m_port = 853;
         if (auto status = detail::set_port(m_channel, m_port); status != ARES_SUCCESS)
            throw system_error(make_ares_error(static_cast<int>(status)), "ares_set_servers_csv");
      }
      else
      {
         //
         // Also before the channel has opened anything. There is one thing these are here for:
         // they turn TCP fast open down, see socket_functions.hpp.
         //
         if (auto status = detail::install_socket_functions(m_channel); status != ARES_SUCCESS)
            throw system_error(make_ares_error(static_cast<int>(status)),
                               "ares_set_socket_functions_ex");
      }
   }
   catch (...)
   {
      if (m_channel)
         ares_destroy(m_channel);

      throw;
   }
}

inline error_code resolver::set_servers(std::string_view servers)
{
   //
   // For DNS over TLS and DNS over QUIC the port to assume is 853, where the list does not name
   // one, and for DNS over HTTPS it is 443. A port that it does name is taken at face value.
   //
   const auto list = m_port ? detail::with_port(servers, m_port, false) : std::string(servers);
   if (list.empty())
      return {};

   detail::log_debug(m_logger, "using DNS server(s) {}", list);
   return make_ares_error(ares_set_servers_csv(m_channel, list.c_str()));
}

//
// c-ares wants the IPv4 address in host byte order and the IPv6 one as its 16 bytes, which are in
// network byte order. Going by the bytes for both does without the byte order of to_uint(), which
// the runtimes need not agree on. All zeros is no address at all, for c-ares as for bind(2).
//
inline void resolver::set_local_address(const IpAddress& address)
{
   detail::log_debug(m_logger, "sending from {}", address.to_string());
   if (address.is_v4())
   {
      const auto bytes = address.to_v4().to_bytes();
      ares_set_local_ip4(m_channel, (unsigned{bytes[0]} << 24) | (unsigned{bytes[1]} << 16) |
                                       (unsigned{bytes[2]} << 8) | unsigned{bytes[3]});
   }
   else
   {
      const auto bytes = address.to_v6().to_bytes();
      ares_set_local_ip6(m_channel, bytes.data());
   }
}

inline void resolver::set_logger(log_function logger) { m_logger = std::move(logger); }

inline resolver::~resolver()
{
#if C_ARES_ASYNC_COROSIO
   if (m_background.joinable())
   {
      detail::log_error(m_logger, "destroyed while launched: join() it first");
      std::terminate();
   }
#endif

   ares_destroy(m_channel); // fails pending queries with ARES_EDESTRUCTION and closes all sockets
   m_sockets.clear();
#if C_ARES_ASYNC_ASIO
   m_timer->cancel();
#endif
}

// --------------------------------------------------------------------------------------------------

//
// The one spelling of the operations that both runtimes have. On Corosio it is all there is; on
// Asio initiate() is a deferred operation with the handler of a completion token behind it,
// so neither runtime pays for a front end it does not use.
//
inline IoTask<resolver::results_type> resolver::resolve(std::string host, std::string service)
{
   co_return co_await detail::initiate<resolve_signature>(
      [&](detail::Completion<resolve_signature> handler) {
         start_resolve(std::move(host), std::move(service), std::move(handler));
      });
}

inline IoTask<resolver::https_results_type> resolver::resolve_https(std::string host)
{
   co_return co_await detail::initiate<https_signature>(
      [&](detail::Completion<https_signature> handler) {
         start_resolve_https(std::move(host), std::move(handler));
      });
}

// --------------------------------------------------------------------------------------------------

inline void resolver::start_resolve(std::string host, std::string service,
                                    detail::Completion<resolve_signature> handler)
{
   //
   // There is no handle for an individual ares_getaddrinfo() request, so cancelling one takes the
   // whole channel with it -- every other lookup in flight included. Good enough while the only
   // thing that ever cancels is the one that stops everything.
   //
   detail::on_cancel(handler, [this] { ares_cancel(m_channel); });

   auto request =
      std::make_unique<detail::resolve_request>(m_executor, m_logger, std::move(handler));

   ares_addrinfo_hints hints{};
   hints.ai_family = AF_UNSPEC;
   hints.ai_socktype = SOCK_STREAM;

   detail::log_debug(m_logger, "ares_getaddrinfo({}, {})...", host, service);
   ares_getaddrinfo(m_channel, host.c_str(), service.empty() ? nullptr : service.c_str(), &hints,
                    &detail::addrinfo_callback, request.release());

   update_timeout();
}

inline void resolver::start_resolve_https(std::string host,
                                          detail::Completion<https_signature> handler)
{
   detail::on_cancel(handler, [this] { ares_cancel(m_channel); });

   auto request = std::make_unique<detail::https_request>(m_executor, m_logger, std::move(handler));

   //
   // ares_search_dnsrec() wants the question as a record rather than as a name, so that it can
   // swap the name out as it works down the search list.
   //
   ares_dns_record_t* query = nullptr;
   auto status =
      ares_dns_record_create(&query, 0, ARES_FLAG_RD, ARES_OPCODE_QUERY, ARES_RCODE_NOERROR);
   if (status == ARES_SUCCESS)
      status = ares_dns_record_query_add(query, host.c_str(), ARES_REC_TYPE_HTTPS, ARES_CLASS_IN);

   if (status == ARES_SUCCESS)
   {
      detail::log_debug(m_logger, "ares_search_dnsrec({}, HTTPS)...", host);

      //
      // The callback owns the request from here on, and may well have run and freed it before
      // this call returns -- ARES_EFORMERR is the one status that does not reach it.
      //
      status = ares_search_dnsrec(m_channel, query, &detail::https_callback, request.get());
      if (status != ARES_EFORMERR)
      {
         request.release();
         ares_dns_record_destroy(query);
         update_timeout();
         return;
      }
   }

   ares_dns_record_destroy(query);

   //
   // Nothing was enqueued and nothing will call the callback, so the request is still ours to
   // finish. Both ways of getting here mean a bug or an allocation failure right in this
   // function, not anything the name could have done.
   //
   detail::log_error(m_logger, "HTTPS query for {}: {}", host, ares_strerror(status));
   detail::clear_on_cancel(request->handler);

   detail::complete(std::move(request->handler), m_executor, make_ares_error(status),
                    https_results_type());
}

// --------------------------------------------------------------------------------------------------

inline void resolver::socket_state_callback(void* data, ares_socket_t fd, int readable,
                                            int writable)
{
   static_cast<resolver*>(data)->on_socket_state(fd, readable != 0, writable != 0);
}

inline void resolver::on_socket_state(ares_socket_t fd, bool readable, bool writable)
{
   detail::log_debug(m_logger, "socket state: fd={} readable={} writable={}", fd, readable,
                     writable);

   //
   // Neither readable nor writable means c-ares is about to close the socket. The file descriptor
   // is still valid at this point, so this is our chance to get it out of Asio's reactor.
   //
   if (!readable && !writable)
   {
      if (auto it = m_sockets.find(fd); it != m_sockets.end())
      {
         it->second->detach();
         m_sockets.erase(it);
      }
      return;
   }

   auto& socket = m_sockets[fd];
   if (!socket)
   {
      //
      // We are a callback of c-ares', called from inside one of its own functions, and an
      // exception has no way through that: a socket we cannot watch leaves its query to time out
      // instead, which is the same thing that happens to a query whose answer never comes.
      //
      try
      {
#if C_ARES_ASYNC_COROSIO
#if C_ARES_ASYNC_ANYHTTP
         if (auto bridge = m_anyhttp ? m_anyhttp->find_descriptor(fd) : std::nullopt)
            socket = std::make_shared<socket_watch>(
               std::make_unique<detail::anyhttp_descriptor>(std::move(*bridge)), fd);
#endif
         if (!socket)
            socket = std::make_shared<socket_watch>(m_backend->make_descriptor(fd), fd);
#else
#if C_ARES_ASYNC_ANYHTTP
         if (auto bridge = m_anyhttp ? m_anyhttp->find_descriptor(fd) : std::nullopt)
            socket = std::make_shared<socket_watch>(std::move(*bridge), fd);
#endif
         if (!socket)
            socket = std::make_shared<socket_watch>(m_executor, fd);
#endif
      }
      catch (const std::exception& error)
      {
         detail::log_error(m_logger, "fd={} cannot be watched: {}", fd, error.what());
         m_sockets.erase(fd);
         return;
      }
   }

   socket->want_read = readable;
   socket->want_write = writable;
   arm(socket);
}

inline void resolver::arm([[maybe_unused]] const std::shared_ptr<socket_watch>& socket)
{
#if C_ARES_ASYNC_COROSIO
   //
   // run() waits for whatever the sockets are interested in, as it finds them each time round.
   // All it needs to hear is that there is something new.
   //
   wake();
#else
   if (!socket->is_open())
      return;

   //
   // The handlers below find their way back through the socket rather than through 'this'. A
   // wait that is cancelled may have completed already, with its handler on its way, and by the
   // time that one runs the socket may be gone -- and the resolver with it, which is where every
   // socket goes in the end. So a socket that is still there says the resolver is, too.
   //
   const auto [want_read, want_write] = socket->interest();

   if (want_read && !socket->waiting_read)
   {
      socket->waiting_read = true;
      socket->wait(detail::wait_type::read,
                   [this, weak = std::weak_ptr(socket)](const error_code& ec) {
                      if (const auto socket = weak.lock())
                         on_socket_event(socket, ARES_FD_EVENT_READ, ec);
                   });
   }

   if (want_write && !socket->waiting_write)
   {
      socket->waiting_write = true;
      socket->wait(detail::wait_type::write,
                   [this, weak = std::weak_ptr(socket)](const error_code& ec) {
                      if (const auto socket = weak.lock())
                         on_socket_event(socket, ARES_FD_EVENT_WRITE, ec);
                   });
   }
#endif
}

inline void resolver::on_socket_event(const std::shared_ptr<socket_watch>& socket,
                                      unsigned int event, const error_code& ec)
{
   (event == ARES_FD_EVENT_READ ? socket->waiting_read : socket->waiting_write) = false;

   if (ec)
      return; // cancelled, i.e. the descriptor was detached underneath us

   //
   // c-ares may have lost interest in this direction while we were waiting for it: a socket that
   // has just sent its query is writable all the time, so a wait for writability that was armed
   // for the connect is ready right away, and the socket state callback has said "read only"
   // since. Handing that readiness to c-ares anyway makes it drop the connection.
   //
   if (!(event == ARES_FD_EVENT_READ ? socket->want_read : socket->want_write))
   {
      arm(socket);
      return;
   }

   //
   // Get the TCP connect and the TLS handshake out of the way first -- c-ares is only ever shown
   // a socket it can talk DNS on, and until then this readiness is none of its business.
   //
   if (m_tls)
   {
      socket->tls_interest = m_tls->advance(socket->fd, event == ARES_FD_EVENT_WRITE);
      if (socket->tls_interest != detail::tls_transport::interest::none)
      {
         arm(socket);
         return;
      }
   }

   //
   // ares_process_fds() takes an array, and processing several sockets in one call is cheaper than
   // one call per socket -- with one completion per descriptor, we get one at a time.
   //
   const ares_fd_events_t events{socket->fd, event};
   ares_process_fds(m_channel, &events, 1, ARES_PROCESS_FLAG_NONE);

   //
   // The socket state callback only fires on *changes*, so anything c-ares is still interested in
   // has to be re-armed here. If the socket was closed during processing, arm() does nothing.
   //
   arm(socket);
   update_timeout();
}

// --------------------------------------------------------------------------------------------------

inline void resolver::update_timeout()
{
#if C_ARES_ASYNC_COROSIO
   wake(); // run() asks ares_timeout() itself, each time round
#else
   timeval tv{};
   if (ares_timeout(m_channel, nullptr, &tv) == nullptr)
   {
      m_timer->cancel(); // nothing in flight
      return;
   }

   using namespace std::chrono;
   const auto delay =
      duration_cast<steady_clock::duration>(seconds(tv.tv_sec) + microseconds(tv.tv_usec));

   //
   // A timer that has expired already, with only its callback left to run, is not called back
   // once it has been re-armed or cancelled -- nor after the resolver, and the timer with it, is
   // gone.
   //
   m_timer->arm(delay, [this] { on_timeout(); });
#endif
}

inline void resolver::on_timeout()
{
   detail::log_debug(m_logger, "query timeout");
   ares_process_fds(m_channel, nullptr, 0, ARES_PROCESS_FLAG_NONE);
   update_timeout();
}

#if C_ARES_ASYNC_COROSIO

// --------------------------------------------------------------------------------------------------

//
// Whatever changes what there is to wait for -- a lookup that sends a query, a socket that c-ares
// opens, a stop request that cancels the queries -- happens either while run() is suspended in
// when_any, which this wakes it from, or while run() hands c-ares what it has waited for, after
// which it looks at everything again anyway. A wakeup with nobody waiting is kept for the next
// wait, which then comes back right away.
//
inline void resolver::wake()
{
   if (!m_processing)
      m_wakeup.wake();
}

//
// Structured concurrency with combinators only. Each time round, this makes a wait of its own for
// everything there is to wait for -- each socket in each direction that c-ares, or the TLS
// handshake, is interested in, the next timeout of c-ares', and a wakeup for whatever changes in
// the meantime -- and races them with when_any. The first one that is through wins, the others
// are stopped, and when_any comes back once every one of them is through. Then what won is handed
// to c-ares, with nothing pending, and it starts over.
//
// That stops and starts a wait for every socket on every event, which a set of tasks that could
// grow and shrink while it runs would do without. Capy has no such thing -- and a resolver has a
// socket or two at a time.
//
// Every wait is a coroutine of its own, as when_any takes a range of one type only: the socket's,
// the backend's delay and Capy's waker are three.
//
inline IoTask<> resolver::run()
{
   const auto ready = [](std::shared_ptr<socket_watch> socket, wait_type type) -> IoTask<> {
      co_return results<>{co_await socket->wait(type)};
   };

   const auto woken = [](boost::capy::async_waker& wakeup) -> IoTask<> {
      co_return co_await wakeup.wait();
   };

   //
   // What each wait is for, by its index in the range.
   //
   struct cause
   {
      std::shared_ptr<socket_watch> socket; // or none, for the wakeup and the timeout
      unsigned int event = ARES_FD_EVENT_NONE; // ARES_FD_EVENT_READ or _WRITE, for a socket
      bool timeout = false;
   };

   //
   // Two of these would wait on the one waker, which takes one waiter at a time.
   //
   if (m_running)
      throw std::logic_error("c_ares_async::resolver::run: running already");

   struct running
   {
      bool& flag;
      explicit running(bool& flag) : flag(flag) { flag = true; }
      ~running() { flag = false; }
      running(const running&) = delete;
      running& operator=(const running&) = delete;
   };
   const running guard(m_running);

   detail::log_debug(m_logger, "running");
   for (;;)
   {
      // Hoisted out of the condition: GCC cannot parse a co_await inside a member call.
      const std::stop_token token = co_await boost::capy::this_coro::stop_token;
      if (token.stop_requested())
         break;

      std::vector<IoTask<>> waits;
      std::vector<cause> causes;

      waits.push_back(woken(m_wakeup));
      causes.emplace_back();

      for (const auto& [fd, socket] : m_sockets)
      {
         if (!socket->is_open())
            continue;

         const auto [read, write] = socket->interest();
         if (read)
         {
            waits.push_back(ready(socket, wait_type::read));
            causes.push_back({.socket = socket, .event = ARES_FD_EVENT_READ});
         }
         if (write)
         {
            waits.push_back(ready(socket, wait_type::write));
            causes.push_back({.socket = socket, .event = ARES_FD_EVENT_WRITE});
         }
      }

      if (timeval tv{}; ares_timeout(m_channel, nullptr, &tv))
      {
         using namespace std::chrono;
         waits.push_back(m_backend->delay(
            duration_cast<steady_clock::duration>(seconds(tv.tv_sec) + microseconds(tv.tv_usec))));
         causes.push_back({.timeout = true});
      }

      //
      // Nobody wins where every wait was stopped, which is what a stop request of our own does.
      // The waits come back with an error then, and so does when_any.
      //
      const auto winner = co_await boost::capy::when_any(std::move(waits));
      if (winner.index() == 0)
         continue;

      const auto& cause = causes[std::get<1>(winner)];
      m_processing = true;
      if (cause.socket)
         on_socket_event(cause.socket, cause.event, {});
      else if (cause.timeout)
         on_timeout();
      m_processing = false;
   }

   //
   // Nothing will complete what is still pending once this is done: it fails now, rather than
   // never.
   //
   detail::log_debug(m_logger, "stopped");
   m_processing = true;
   ares_cancel(m_channel);
   m_processing = false;

#if C_ARES_ASYNC_ANYHTTP
   //
   // And the connections of DoQ and DoH end, as they would keep running anyhttp's coroutines
   // after this is through. c-ares finds the end of their streams when it runs again, see
   // anyhttp_transport::join().
   //
   if (m_anyhttp)
      co_await m_anyhttp->join();
#endif

   co_return results<>{errors::canceled};
}

//
// run(), started and joined the way detail::Background does it. See corosio/background.hpp.
//
inline void resolver::launch() { m_background.launch(m_executor, run()); }

inline Task<void> resolver::join()
{
   m_background.request_stop();
   co_await m_background.join();
}

#endif // C_ARES_ASYNC_COROSIO

} // namespace c_ares_async::inline C_ARES_ASYNC_RUNTIME
