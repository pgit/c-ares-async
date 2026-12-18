// Copyright (c) 2026 Peter Eisenlohr
// SPDX-License-Identifier: BSL-1.0

#include <c_ares_async/ext/corosio/io_backend.hpp>

#include <boost/capy/cond.hpp>
#include <boost/corosio/delay.hpp>
#include <boost/corosio/tcp_socket.hpp>
#include <boost/corosio/udp_socket.hpp>
#include <boost/corosio/wait_type.hpp>

#include <sys/socket.h>

#include <cerrno>
#include <chrono>
#include <memory>
#include <tuple>
#include <type_traits>
#include <utility>
#include <variant>

namespace c_ares_async
{

namespace
{

//
// One socket of c-ares', watched but not owned.
//
// Corosio has no descriptor type that would take any file descriptor: readiness comes from the
// sockets, which is where assign() adopts one that was made elsewhere -- and the socket has to be
// of the right kind, so which one it is comes from SO_TYPE. Either way nothing but wait() is ever
// called on it, and release() hands the descriptor back to c-ares' ownership.
//
class corosio_descriptor final : public io_descriptor
{
public:
   corosio_descriptor(const Executor& executor, int fd)
   {
      int type = 0;
      socklen_t length = sizeof(type);
      if (::getsockopt(fd, SOL_SOCKET, SO_TYPE, &type, &length) != 0)
         throw system_error(error_code(errno, std::system_category()), "getsockopt(SO_TYPE)");

      auto state = std::make_shared<socket_state>();
      const auto ec =
         type == SOCK_STREAM
            ? state->socket.emplace<boost::corosio::tcp_socket>(executor.context()).assign(fd)
            : state->socket.emplace<boost::corosio::udp_socket>(executor.context()).assign(fd);
      if (ec)
         throw system_error(ec, "assign");

      m_state = std::move(state);
   }

   ~corosio_descriptor() override { release(); }

   corosio_descriptor(const corosio_descriptor&) = delete;
   corosio_descriptor& operator=(const corosio_descriptor&) = delete;

   bool is_open() const noexcept override { return m_state != nullptr; }

   void detach() override { release(); }

   //
   // The state is taken along when the wait is made, not when it starts: what awaits it may well
   // start it later, by which time the socket may have been detached.
   //
   // Corosio answers "is this socket ready" with a poll() of its own before it parks anything, so
   // the wait may well complete right where it starts. That is no problem as long as nobody
   // starts it from inside c-ares, which does not survive being re-entered: resolver::run() starts
   // its waits from its own loop, with nothing of c-ares' on the stack.
   //
   Task<error_code> wait(wait_type type) override { return wait(m_state, type); }

private:
   struct socket_state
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

   static Task<error_code> wait(std::shared_ptr<socket_state> state, wait_type type)
   {
      if (!state)
         co_return errors::canceled;

      co_return co_await state->wait(type);
   }

   //
   // A wait that is still pending holds the socket alive until it is through, which is why the
   // state lives in a shared_ptr of its own: release() cancels it, and it completes later.
   //
   void release()
   {
      if (!m_state)
         return;

      std::visit(
         [](auto& socket) {
            if constexpr (!std::is_same_v<std::decay_t<decltype(socket)>, std::monostate>)
               if (socket.is_open())
                  (void)socket.release();
         },
         m_state->socket);

      m_state.reset();
   }

   std::shared_ptr<socket_state> m_state;
};

// --------------------------------------------------------------------------------------------------

class corosio_backend final : public io_backend
{
public:
   explicit corosio_backend(Executor executor) : m_executor(std::move(executor)) {}

   Executor get_executor() const override { return m_executor; }

   std::unique_ptr<io_descriptor> make_descriptor(int fd) override
   {
      return std::make_unique<corosio_descriptor>(m_executor, fd);
   }

   IoTask<> delay(std::chrono::steady_clock::duration duration) override { return wait(duration); }

private:
   static IoTask<> wait(std::chrono::steady_clock::duration duration)
   {
      co_return co_await boost::corosio::delay(duration);
   }

   Executor m_executor;
};

} // namespace

std::unique_ptr<io_backend> make_corosio_backend(Executor executor)
{
   return std::make_unique<corosio_backend>(std::move(executor));
}

} // namespace c_ares_async
