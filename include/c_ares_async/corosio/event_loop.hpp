// Copyright (c) 2026 Peter Eisenlohr
// SPDX-License-Identifier: BSL-1.0

//
// The event loop of Corosio, see ../detail/event_loop.hpp. asio/event_loop.hpp has the
// documentation of each of these, and what is said here is what differs.
//
#pragma once

#include <c_ares_async/runtime.hpp>

#include <boost/capy/cond.hpp>
#include <boost/corosio/endpoint.hpp>
#include <boost/corosio/ip_address.hpp>
#include <boost/corosio/ipv4_address.hpp>
#include <boost/corosio/ipv6_address.hpp>
#include <boost/corosio/tcp_socket.hpp>
#include <boost/corosio/udp_socket.hpp>
#include <boost/corosio/wait_type.hpp>

#include <netinet/in.h>
#include <sys/socket.h>

#include <array>
#include <cstring>
#include <memory>
#include <optional>
#include <string>
#include <tuple>
#include <utility>
#include <variant>

namespace c_ares_async::inline corosio::detail
{

enum class wait_type
{
   read,
   write
};

//
// One socket of c-ares', watched but not owned.
//
// Corosio has no descriptor type that would take any file descriptor: readiness comes from the
// sockets, which is where assign() adopts one that was made elsewhere -- and the socket has to be
// of the right kind, so which one it is comes from SO_TYPE. Either way nothing but wait() is ever
// called on it, and release() hands the descriptor back to c-ares' ownership.
//
// Unlike Asio's, this one starts nothing of its own: wait() is a coroutine that its caller
// awaits, which is resolver::run(). See there.
//
class Descriptor
{
public:
   Descriptor(const Executor& executor, int fd)
   {
      int type = 0;
      socklen_t length = sizeof(type);
      if (::getsockopt(fd, SOL_SOCKET, SO_TYPE, &type, &length) != 0)
         throw system_error(last_error(), "getsockopt(SO_TYPE)");

      auto impl = std::make_shared<state>();
      const auto ec =
         type == SOCK_STREAM
            ? impl->socket.emplace<boost::corosio::tcp_socket>(executor.context()).assign(fd)
            : impl->socket.emplace<boost::corosio::udp_socket>(executor.context()).assign(fd);
      if (ec)
         throw system_error(ec, "assign");

      impl_ = std::move(impl);
   }

   ~Descriptor() { detach(); }

   Descriptor(const Descriptor&) = delete;
   Descriptor& operator=(const Descriptor&) = delete;

   bool is_open() const noexcept { return impl_ != nullptr; }

   //
   // A wait that is still pending holds the socket alive until it is through, which is why the
   // state lives in a shared_ptr of its own: release() cancels it, and it completes later.
   //
   void detach()
   {
      if (!impl_)
         return;

      std::visit(
         [](auto& socket) {
            if constexpr (!std::is_same_v<std::decay_t<decltype(socket)>, std::monostate>)
               if (socket.is_open())
                  (void)socket.release();
         },
         impl_->socket);

      impl_.reset();
   }

   //
   // Waits until the socket is ready for 'type', as part of the coroutine that awaits it: its
   // stop token cancels the wait, and so does detach(). Either way it comes back with
   // errors::canceled, and with no error where the socket is ready.
   //
   // The state is taken along when the wait is made, not when it starts: what awaits it may well
   // start it later, by which time the socket may have been detached.
   //
   // Corosio answers "is this socket ready" with a poll() of its own before it parks anything, so
   // the wait may well complete right where it starts. That is no problem as long as nobody
   // starts it from inside c-ares, which does not survive being re-entered: resolver::run() starts
   // its waits from its own loop, with nothing of c-ares' on the stack.
   //
   Task<error_code> wait(wait_type type) const { return wait(impl_, type); }

private:
   struct state;

   static Task<error_code> wait(std::shared_ptr<state> impl, wait_type type)
   {
      if (!impl)
         co_return errors::canceled;

      co_return co_await impl->wait(type);
   }

   struct state
   {
      //
      // The two socket types have awaitables of their own, so this is a coroutine picking one of
      // them rather than a visit, which would have to come back with a common type.
      //
      Task<error_code> wait(wait_type type)
      {
         const auto what = type == wait_type::read ? boost::corosio::wait_type::read
                                                   : boost::corosio::wait_type::write;

         error_code ec;
         if (auto* tcp = std::get_if<boost::corosio::tcp_socket>(&socket))
            std::tie(ec) = co_await tcp->wait(what);
         else if (auto* udp = std::get_if<boost::corosio::udp_socket>(&socket))
            std::tie(ec) = co_await udp->wait(what);
         else
            co_return errors::canceled; // released underneath us

         //
         // A socket that has failed is ready as far as a wait is concerned: whoever owns it --
         // c-ares, or the TLS session underneath it -- is the one to find the failure out, by
         // reading or writing, and to fail or retry its query over it. Corosio reports the error
         // of the socket as the error of the wait, where Asio reports such a wait as ready,
         // so this is where the two are made to say the same thing.
         //
         if (ec && ec != boost::capy::cond::canceled && ec != std::errc::bad_file_descriptor)
            ec = {};

         co_return ec;
      }

      std::variant<std::monostate, boost::corosio::tcp_socket, boost::corosio::udp_socket> socket;
   };

   std::shared_ptr<state> impl_;
};

inline std::string address_text(const std::array<unsigned char, 4>& bytes)
{
   return boost::corosio::ipv4_address(bytes).to_string();
}

inline std::string address_text(const std::array<unsigned char, 16>& bytes)
{
   return boost::corosio::ipv6_address(bytes).to_string();
}

inline std::optional<TcpEndpoint> make_endpoint(const sockaddr* address, std::size_t length)
{
   if (address->sa_family == AF_INET && length >= sizeof(sockaddr_in))
   {
      sockaddr_in sa{};
      std::memcpy(&sa, address, sizeof(sa));

      boost::corosio::ipv4_address::bytes_type bytes;
      std::memcpy(bytes.data(), &sa.sin_addr, bytes.size());
      return TcpEndpoint(boost::corosio::ipv4_address(bytes), ntohs(sa.sin_port));
   }

   if (address->sa_family == AF_INET6 && length >= sizeof(sockaddr_in6))
   {
      sockaddr_in6 sa{};
      std::memcpy(&sa, address, sizeof(sa));

      boost::corosio::ipv6_address::bytes_type bytes;
      std::memcpy(bytes.data(), &sa.sin6_addr, bytes.size());
      return TcpEndpoint(boost::corosio::ipv6_address(bytes, sa.sin6_scope_id),
                         ntohs(sa.sin6_port));
   }

   return std::nullopt;
}

} // namespace c_ares_async::inline corosio::detail
