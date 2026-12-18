// Copyright (c) 2026 Peter Eisenlohr
// SPDX-License-Identifier: BSL-1.0

//
// The file that tls_options::keylog_file names, for the secrets of the TLS handshakes, in the NSS
// key log format: what SSLKEYLOGFILE names for curl and the browsers, and what Wireshark reads as
// its "(Pre)-Master-Secret log filename" to decrypt a capture with.
//
// https://www.ietf.org/archive/id/draft-ietf-tls-keylogfile-02.html
//
// It is opened the way anyhttp opens it, see its tls_set_keylog_file(): for appending, so that
// other resolvers, anyhttp and other processes can write to the same file, and with mode 0600,
// because whoever can read it can read the traffic.
//
#pragma once

#include <c_ares_async/types.hpp>

#include <fcntl.h>
#include <unistd.h>

#include <cerrno>
#include <string>
#include <string_view>
#include <system_error>

namespace c_ares_async::detail
{

class keylog_file
{
public:
   //
   // None, which takes no lines.
   //
   keylog_file() noexcept = default;

   //
   // Opens 'path', creating it where there is none, or none at all for an empty one. Throws
   // system_error with the error of open() where it can't, which names the file.
   //
   explicit keylog_file(const std::string& path)
   {
      if (path.empty())
         return;

      m_fd = ::open(path.c_str(), O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC, 0600);
      if (m_fd < 0)
         throw system_error(last_error(), "can't open the TLS key log '" + path + "'");
   }

   ~keylog_file()
   {
      if (m_fd >= 0)
         ::close(m_fd);
   }

   keylog_file(const keylog_file&) = delete;
   keylog_file& operator=(const keylog_file&) = delete;

   explicit operator bool() const noexcept { return m_fd >= 0; }

   //
   // Appends 'line', which comes without its newline, as the TLS library's keylog callback has
   // it. One write() for the line and its newline, which O_APPEND keeps in one piece where others
   // write to the file at the same time. A write that fails loses that line, and only that line:
   // the error says why.
   //
   error_code write_line(std::string_view line) const
   {
      if (m_fd < 0)
         return {};

      std::string buffer(line);
      buffer += '\n';
      for (std::string_view rest = buffer; !rest.empty();)
      {
         const auto written = ::write(m_fd, rest.data(), rest.size());
         if (written < 0 && errno == EINTR)
            continue;
         if (written < 0)
            return last_error();
         if (written == 0)
            return make_error_code(errc::io_error);
         rest.remove_prefix(static_cast<std::size_t>(written));
      }
      return {};
   }

private:
   static error_code last_error() noexcept { return {errno, std::system_category()}; }

   int m_fd = -1;
};

} // namespace c_ares_async::detail
