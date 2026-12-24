[![CI](https://github.com/pgit/c-ares-async/actions/workflows/ci.yml/badge.svg)](https://github.com/pgit/c-ares-async/actions/workflows/ci.yml)
[![Documentation](https://img.shields.io/badge/documentation-read-blue)](https://pgit.github.io/c-ares-async/)

# c-ares-async

A small wrapper around the [c-ares](https://c-ares.org/) DNS library that makes its lookups
coroutines, of [Capy](https://github.com/cppalliance/capy). They run on the event loop of
[Corosio](https://github.com/cppalliance/corosio) or, through a thin bridge, on that of
[Asio](https://www.boost.org/doc/libs/release/doc/html/boost_asio.html).

> [!WARNING]
> This repository is purely experimental. It is not meant for production use, and anything in it
> can change or break at any time, without notice.

The resolvers that come with Asio and Corosio run `getaddrinfo()` on a thread: blocking, as many
lookups at a time as there are threads for it, and with addresses for an answer and nothing else.
`c_ares_async::resolver` has c-ares do the asking instead, driven by the event loop of the
application -- no thread of its own, any number of lookups in flight at once, and more to ask for
than addresses:

* **addresses** of a host name, as endpoints to connect to;
* **HTTPS records** ([RFC 9460](https://www.rfc-editor.org/rfc/rfc9460)), which tell a client
  which protocols an endpoint speaks before it connects;
* over UDP and TCP, or over **DNS over TLS** ([RFC 7858](https://www.rfc-editor.org/rfc/rfc7858)),
  which c-ares has no transport for by itself -- and, where it is built with
  [anyhttp](https://github.com/pgit/anyhttp), over **DNS over QUIC**
  ([RFC 9250](https://www.rfc-editor.org/rfc/rfc9250)) and **DNS over HTTPS**
  ([RFC 8484](https://www.rfc-editor.org/rfc/rfc8484)), on Corosio;
* as coroutines that yield the error and the result, and can be cancelled -- from a program that is
  Asio's, with any completion token: `use_awaitable`, `deferred`, `use_future`, a callback.

It is a library that is compiled once and knows neither event loop by name: what it waits on is
behind a small interface, the `io_backend` that a resolver is made with. The one for Asio is in
headers, and so is `capy_spawn()`, which makes an operation of Asio's out of a coroutine of Capy's.
Both are after [nativepg](https://github.com/anarthal/nativepg/pull/157). See
[the event loops](doc/event-loops.rst).

## Example

On Corosio:

```cpp
#include <c_ares_async.hpp>

#include <boost/capy/ex/run_async.hpp>
#include <boost/capy/when_any.hpp>
#include <boost/corosio/io_context.hpp>

#include <iostream>
#include <string>

namespace capy = boost::capy;

c_ares_async::Task<void> lookup(std::string host)
{
   c_ares_async::resolver resolver(co_await capy::this_coro::executor);

   auto work = [&]() -> c_ares_async::IoTask<> {
      const auto [ec, endpoints] = co_await resolver.resolve(host, "443");

      if (ec)
         std::cerr << host << ": " << ec.message() << '\n';

      for (const auto& endpoint : endpoints)
         std::cout << host << ": " << endpoint.address() << '\n';

      co_return {};
   };

   co_await capy::when_any(resolver.run(), work());
}

int main()
{
   boost::corosio::io_context context;
   capy::run_async(context.get_executor())(lookup("example.com"));
   context.run();
}
```

The resolver starts nothing behind anybody's back. What it has to wait for, its sockets and its
timeouts, it waits for in `run()`, next to the lookups: `when_any` stops it once they are through.
Where there is no place for that, `launch()` starts it, and `join()` ends it again.

That is how it looks on Asio, in a coroutine of Asio's and on an `asio::io_context` alone:

```cpp
#include <c_ares_async.hpp>
#include <c_ares_async/ext/asio/capy_spawn.hpp>
#include <c_ares_async/ext/asio/io_backend.hpp>

using c_ares_async::capy_spawn;

asio::awaitable<void> lookup(std::string host)
{
   const auto executor = co_await asio::this_coro::executor;

   c_ares_async::resolver resolver(c_ares_async::make_asio_backend(executor));
   resolver.launch();

   const auto [ec, endpoints] = co_await capy_spawn(executor)(resolver.resolve(host, "443"));

   if (ec)
      std::cerr << host << ": " << ec.message() << '\n';

   for (const auto& endpoint : endpoints)
      std::cout << host << ": " << endpoint.address() << '\n';

   co_await capy_spawn(executor)(resolver.join());
}
```

[`example/corosio/minimal.cpp`](example/corosio/minimal.cpp) and
[`example/asio/minimal.cpp`](example/asio/minimal.cpp) are these two, and
[`example/resolve`](example/resolve) is a command line with everything else, on either event loop
as well: many names at once, HTTPS records, DNS over TLS, cancellation.

## Requirements

* Linux. Sockets are waited on as POSIX descriptors, and nothing else has been tried.
* A C++20 compiler and standard library. clang 23 with libc++ and GCC 14 with libstdc++ are the
  ones the tests run with.
* CMake 3.25 or later.
* [Capy](https://github.com/cppalliance/capy) and
  [Corosio](https://github.com/cppalliance/corosio), which have no releases yet. The build fetches
  them, at the commits that [`CMakeLists.txt`](CMakeLists.txt) pins, unless they are there already.
  They are in the interface, so they are needed on Asio as well.
* [Boost](https://www.boost.org/) 1.88 or later for Asio, of which only headers are used. The
  library itself does without; the bridge, `c_ares_async::asio`, and the tests do not.
* [c-ares](https://c-ares.org/) 1.34 or later. Make that 1.34.7 where lookups get cancelled: up
  to there, `ares_cancel()` can run into
  [GHSA-6wfj-rwm7-3542](https://github.com/c-ares/c-ares/security/advisories/GHSA-6wfj-rwm7-3542),
  and CMake warns about it.
* [OpenSSL](https://www.openssl.org/) 3.2 or later, or [AWS-LC](https://github.com/aws/aws-lc),
  for DNS over TLS.

## Using it

There are two targets: the library, and the bridge for a program that is Asio's, which brings the
library and Boost's headers along.

```cmake
target_link_libraries(app PRIVATE c_ares_async::c_ares_async)   # on Corosio
target_link_libraries(app PRIVATE c_ares_async::asio)           # on Asio, or on both
```

The easy way to have them is to make the sources part of the build, through `FetchContent` or
`add_subdirectory()`. That brings Capy and Corosio as well, and leaves out tests, examples and
documentation:

```cmake
include(FetchContent)

FetchContent_Declare(
    c_ares_async
    GIT_REPOSITORY https://github.com/pgit/c-ares-async.git
    GIT_TAG <tag or commit>)
FetchContent_MakeAvailable(c_ares_async)
```

With the library installed, `find_package()` finds it, and the bridge is a component:

```cmake
find_package(c_ares_async 0.1 REQUIRED)                   # c_ares_async::c_ares_async
find_package(c_ares_async 0.1 REQUIRED COMPONENTS asio)   # and c_ares_async::asio
```

But Capy and Corosio are not installed with it. The targets `Boost::corosio` and `Boost::capy` have
to be there before, from a build that is part of the program's own, and at the very commits that
the library was built with, as nothing about them is stable yet. The package configuration file
names the two.

The library is a static one, or a shared one with `BUILD_SHARED_LIBS`. It asks for C++20.

| Option | Default | |
| --- | --- | --- |
| `C_ARES_ASYNC_TLS` | `OpenSSL` | The TLS library to link, `OpenSSL` or `AWS-LC`. `ssl_ROOT` says where the latter is installed. |
| `C_ARES_ASYNC_ANYHTTP` | `OFF` | Builds DNS over QUIC and DNS over HTTPS into the library: fetches and builds anyhttp, for its QUIC and its HTTP client. With OpenSSL only, for resolvers on Corosio's event loop or Asio's, and without install rules. See [doc/dns-over-quic.rst](doc/dns-over-quic.rst) and [doc/dns-over-https.rst](doc/dns-over-https.rst). |
| `C_ARES_ASYNC_BUILD_TESTS` | top-level only | Builds the tests. Also off where `BUILD_TESTING` is. |
| `C_ARES_ASYNC_TEST_EVENT_LOOP` | `COROSIO` | The event loop that the tests have the resolver on, `COROSIO` or `ASIO`. It makes no difference to the library. |
| `C_ARES_ASYNC_BUILD_EXAMPLES` | top-level only | Builds the examples. |
| `C_ARES_ASYNC_BUILD_DOCS` | top-level only | Builds the code of the guide, and adds the `docs` target where there is a `doxygen` and a `python3` to make them with. |
| `C_ARES_ASYNC_INSTALL` | top-level only | Generates the install rules: the library, the headers and the CMake package. |

## Building, testing, installing

The build files set no compiler and no flags of their own. What the repository is developed with
is in [`CMakePresets.json`](CMakePresets.json), for the toolchain that the devcontainer brings
(clang, libc++, Boost, c-ares, OpenSSL, AWS-LC, GoogleTest):

```sh
cmake --preset dev
cmake --build --preset dev
ctest --preset dev
```

Each preset has a directory of its own, `build-` and its name, but for `dev`, which is in `build`.
The plain ones are on Corosio:

| Preset | |
| --- | --- |
| `dev` | Debug, with clang, libc++ and AWS-LC. The one to work with. |
| `release` | The same, optimized. |
| `asan`, `tsan` | With the address and undefined behaviour sanitizers, and with the thread sanitizer. |
| `shared` | With shared libraries. |
| `openssl`, `openssl-release` | OpenSSL instead of AWS-LC. |
| `gcc`, `gcc-release` | GCC, libstdc++ and OpenSSL. |

With `anyhttp` in front, DNS over QUIC and DNS over HTTPS are built in, which takes OpenSSL:
`anyhttp`, `anyhttp-release`, `anyhttp-asan`, `anyhttp-tsan` and `anyhttp-gcc`.

With `asio` in front, the tests have the resolver on Asio's event loop instead. The library is the
same: `asio`, `asio-release`, `asio-asan`, `asio-tsan`, `asio-openssl` and `asio-gcc`, and with
DNS over QUIC and DNS over HTTPS on Asio's event loop as well, `asio-anyhttp`, `asio-anyhttp-asan`
and `asio-anyhttp-tsan`.

Anywhere else it is a CMake project like any other:

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build
cmake --install build --prefix /usr/local
```

The tests need no network. They ask a DNS server of their own, which runs in the test on the
loopback interface and answers over UDP, TCP and TLS. The resolver is on Corosio's event loop in
them, or on Asio's with `C_ARES_ASYNC_TEST_EVENT_LOOP=ASIO`; most of the tests are the same.
[GoogleTest](https://github.com/google/googletest) is used where it is installed and fetched where
it is not. Two of the tests build a project of their own, [`test/cmake_test`](test/cmake_test),
against the installed library and against the source tree -- which is what keeps the CMake snippets
above true. Others compile each header on its own, and link the library into a shared one.

## Documentation

`cmake --build build --target docs` makes all of it into one site with
[Sphinx](https://www.sphinx-doc.org), see [doc](doc/README.md):

* [The programmer's guide](doc/programmers-guide.rst): what a program does with the library, step
  by step and with code. This is the place to start.
* [The API reference](doc/reference.rst), made from the comments in
  [`include/c_ares_async`](include/c_ares_async) by [Doxygen](https://www.doxygen.nl).
* [How the integration works](doc/design.rst): c-ares in an event loop.
* [The event loops](doc/event-loops.rst): the backends for Corosio and Asio, and what they have to do.
* [HTTPS records](doc/https-records.rst)
* [DNS over TLS](doc/dns-over-tls.rst)
* [DNS over QUIC](doc/dns-over-quic.rst)
* [DNS over HTTPS](doc/dns-over-https.rst)

## Good to know

* **Nothing is received without `run()`.** Next to the lookups under `when_any`, or with
  `launch()`. A resolver that is launched has to be joined before it goes: one that is not ends the
  program with `std::terminate`, as a `std::thread` does.
* **Cancelling one lookup cancels all of them.** c-ares has no handle for a single request, so
  what a cancellation can do is `ares_cancel()`, for the whole resolver. Every pending operation
  then completes with `c_ares_async::errors::canceled`, which compares equal to
  `errc::operation_canceled`. What cancels a lookup is the stop token of the coroutine that awaits
  it, which `capy_spawn()` triggers on a terminal cancellation of Asio's, and on no other. Mind
  `capy::when_all`, which stops the other branches once one of them fails.
* **A resolver is for one thread at a time,** and any number of them may be in use at once. Where
  the context runs on several threads, make the resolver's executor a strand, and use the resolver
  from inside it only, cancelling included. The resolver calls neither `ares_library_init()` nor
  `ares_library_cleanup()`, which are not thread safe.
* **The library does not log.** What it would have logged goes to the function given to
  `resolver::set_logger()`, which is where the reason for a failed TLS handshake is to be found.
* **There is no promise of a stable interface before 1.0.** The minor version is part of the name
  of the shared library until then, and `find_package(c_ares_async 0.1)` does not accept 0.2.

## License

Distributed under the Boost Software License, Version 1.0. See [LICENSE_1_0.txt](LICENSE_1_0.txt)
or https://www.boost.org/LICENSE_1_0.txt.
