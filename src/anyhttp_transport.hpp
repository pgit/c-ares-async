// Copyright (c) 2026 Peter Eisenlohr
// SPDX-License-Identifier: BSL-1.0

//
// DNS over QUIC (RFC 9250) and DNS over HTTPS (RFC 8484) for c-ares, with anyhttp. Only part of
// the library where it is built with C_ARES_ASYNC_ANYHTTP. anyhttp makes its own sockets and
// timers, with a backend of its own for the resolver's event loop, Corosio's or Asio's: see
// backend_of() in anyhttp_transport.cpp.
//
// c-ares has DNS over TCP, which is length-prefixed messages on a byte stream. DoQ is the same
// messages with the same prefix, one on each QUIC stream of its own (RFC 9250, section 4.2), and
// DoH is the same messages without the prefix, one in the body of each HTTP request (RFC 8484,
// section 4.1). So c-ares does DNS over TCP, as it does for DNS over TLS, and the socket
// functions are where the transport goes in, as they are for TLS: what c-ares sends on a socket
// of ours is cut into its messages, and each goes out on a stream of its own; what comes back is
// what it receives.
//
//    c-ares  --[len][query]-->  asendto()   --> bridge --> QUIC stream, ID 0, FIN    --> server
//    c-ares  <--[len][answer]-- arecvfrom() <-- bridge <-- QUIC stream, ID put back  <-- server
//
//    c-ares  --[len][query]-->  asendto()   --> bridge --> POST, ID 0                --> server
//    c-ares  <--[len][answer]-- arecvfrom() <-- bridge <-- 200, ID put back, prefixed <-- server
//
// The bridge is in anyhttp_bridge.hpp, which is the c-ares side of it, and the protocols in
// doq_bridge.hpp and doh_bridge.hpp.
//
// Where TLS has a socket of the system's under it, QUIC has a UDP socket, its retransmissions and
// its timers, which are anyhttp's, and HTTP/2 a session that is anyhttp's as well, with nothing
// whose readiness would mean that an answer is there. So a socket of ours is no socket at all --
// the descriptor c-ares gets is only there to reserve its number -- and it says itself when it can
// be read: the resolver waits on a descriptor of ours for it, in place of one of the event loop's.
// What c-ares waits for and when it gives up are what they are for TCP.
//
// A connection that cannot be made, or goes away, is the end of the stream to c-ares, which fails
// the server the way it does for TCP.
//
// https://www.rfc-editor.org/rfc/rfc9250
// https://www.rfc-editor.org/rfc/rfc8484
// https://c-ares.org/docs/ares_set_socket_functions_ex.html
//
#pragma once

#include <c_ares_async/io_backend.hpp>
#include <c_ares_async/logging.hpp>
#include <c_ares_async/tls_options.hpp>
#include <c_ares_async/types.hpp>

#include <anyhttp/io_backend.hpp>
#include <anyhttp/runtime.hpp>

#include <ares.h>

#include <map>
#include <memory>

namespace c_ares_async::detail
{

class anyhttp_bridge;

class anyhttp_transport
{
public:
   //
   // 'options' say which of the two protocols it is: DoH with 'https', DoQ with 'quic'.
   //
   // 'logger' is the resolver's, and looked at afresh for every message. What runs on after the
   // resolver is gone -- a connection that is still being made, a query that is still out -- does
   // not look at it any more.
   //
   // Throws system_error with errc::operation_not_supported where the executor is on an event
   // loop that anyhttp has no backend for: neither Corosio's nor Asio's.
   //
   anyhttp_transport(Executor executor, tls_options options, const log_function& logger);
   ~anyhttp_transport();

   anyhttp_transport(const anyhttp_transport&) = delete;
   anyhttp_transport& operator=(const anyhttp_transport&) = delete;

   //
   // Hands our socket functions to the channel, which must not have opened any sockets yet.
   //
   void install(ares_channel_t* channel);

   //
   // What the resolver waits on for 'fd' if it is a socket of ours, or null for one of the
   // system's, which the event loop waits on as ever.
   //
   // It can be read once there is an answer, or once the connection is over, which c-ares reads
   // as the end of its stream. It can always be written, as what c-ares sends is taken as a whole.
   //
   // A wait that is ready completes from the executor's queue, never from inside the call, as
   // c-ares does not survive being called back from inside its own functions.
   //
   std::unique_ptr<io_descriptor> make_descriptor(ares_socket_t fd) const;

   //
   // Ends every connection there is, and waits until nothing of them runs any more: what the
   // bridges run, down to anyhttp's coroutines that drive the connections. That is the orderly
   // end of each, which waits for the server as long as anyhttp lets it, see the bridges'
   // on_stop(). The caller's stop token does not cut it short.
   //
   // c-ares keeps its sockets, whose bridges are stopped now: once it reads one again, it reads
   // the end of the stream, and makes a new connection for what it sends next. That is how the
   // resolver's run() ends.
   //
   Task<void> join();

private:
   //
   // The socket functions themselves. c-ares calls the static thunks, which forward here.
   //
   ares_socket_t on_socket(int domain, int type, int protocol);
   int on_close(ares_socket_t fd);
   int on_setsockopt(ares_socket_t fd, ares_socket_opt_t opt, const void* value,
                     ares_socklen_t size);
   int on_connect(ares_socket_t fd, const struct sockaddr* address, ares_socklen_t length);
   ares_ssize_t on_recv(ares_socket_t fd, void* buffer, size_t length);
   ares_ssize_t on_send(ares_socket_t fd, const void* buffer, size_t length, int flags);
   int on_getsockname(ares_socket_t fd, struct sockaddr* address, ares_socklen_t* length);
   int on_bind(ares_socket_t fd, const struct sockaddr* address, ares_socklen_t length);

   std::shared_ptr<anyhttp_bridge> make_bridge(ares_socket_t fd, int domain) const;
   anyhttp_bridge* find(ares_socket_t fd) const;

   static const struct ares_socket_functions_ex& functions();

   Executor m_executor;
   anyhttp::bound_io_backend m_backend; // the same event loop, as anyhttp has it
   tls_options m_options;
   const log_function& m_logger;
   anyhttp::Scope m_scope; // what the bridges run, see join()
   std::map<ares_socket_t, std::shared_ptr<anyhttp_bridge>> m_bridges;
};

} // namespace c_ares_async::detail
