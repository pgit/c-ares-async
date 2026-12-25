.. cpp:namespace:: c_ares_async

The event loops: Corosio and Asio
=================================

The library is written once, in coroutines of `Capy <https://github.com/cppalliance/capy>`__'s and
with the types of `Corosio <https://github.com/cppalliance/corosio>`__'s, and compiled once. What it
waits on is behind an interface, the :cpp:class:`io_backend` that a :cpp:class:`resolver` is made
with. There are two of them:

.. list-table::
   :header-rows: 1

   * -
     - Corosio
     - Asio
   * - What to link
     - ``c_ares_async::c_ares_async``
     - ``c_ares_async::asio``, which is headers on top of it
   * - The resolver is made with
     - an executor or a strand, or :cpp:func:`make_corosio_backend`
     - :cpp:func:`make_asio_backend`, which takes any executor of Asio's, strands among them
   * - What runs
     - a ``corosio::io_context``
     - an ``asio::io_context``, and nothing of Corosio's
   * - The lookups are
     - coroutines of Capy's
     - the same, through :cpp:func:`capy_spawn` operations that take any completion token
   * - What cancels them
     - the ``std::stop_token`` of the awaiting coroutine
     - the same, which :cpp:func:`capy_spawn` triggers on a terminal cancellation
   * - A deadline
     - ``corosio::timeout()``
     - ``cancel_after()``
   * - DNS over TLS
     - yes
     - yes
   * - DNS over QUIC and HTTPS
     - where the library is built with ``C_ARES_ASYNC_ANYHTTP``
     - the same, see :ref:`below <event-loops-anyhttp>`

Both can be in one program, as :src:`test/both_loops_test.cpp` has them: it is the same resolver
either way, and nothing about it is decided when it is compiled.

The approach is that of `nativepg <https://github.com/anarthal/nativepg/pull/157>`__, and so are
:cpp:func:`capy_spawn` and what it takes to run a coroutine of Capy's on an executor of Asio's.

The interface
-------------

A backend has an executor and can do two things: watch a file descriptor, and wait for a time.

.. code-block:: cpp

   class io_backend
   {
   public:
      virtual Executor get_executor() const = 0;
      virtual std::unique_ptr<io_descriptor> make_descriptor(int fd) = 0;
      virtual IoTask<> delay(std::chrono::steady_clock::duration duration) = 0;
   };

nativepg's makes transports, which connect, read and write. This one does not have to, as c-ares
opens its sockets and does the I/O on them itself, with a TLS session under them for DNS over TLS.
All that it needs from the event loop is to be told when a socket is ready, see :doc:`design`.

A program can bring a backend of its own for an event loop of its own. What that has to keep to, and
what the two that are there have to do for it:

* **The tasks do not refer to the backend or the descriptor.** Either may go while a wait is still
  there, started or not. Both backends have the state of a descriptor in a ``std::shared_ptr``, which
  the wait takes along.
* **Detaching completes what is pending,** with :cpp:var:`errors::canceled`, and leaves the
  descriptor open: it is c-ares that closes it.
* **A socket that has failed is ready.** Whoever owns the socket is the one to find the failure out,
  by reading or writing. Asio reports such a wait as ready. Corosio reports the error of the socket,
  which its backend turns into the same.
* **SO_ERROR is gone once it is read,** and an event loop may well read it. Corosio's does, which is
  why the TLS transport asks ``getpeername()`` whether its connection is up.

Where the code is
-----------------

.. list-table::

   * - :src:`include/c_ares_async/io_backend.hpp`
     - the interface
   * - :src:`src/corosio_backend.cpp`
     - the one for Corosio, which is part of the library. Corosio has no type for just any file
       descriptor, so it has c-ares' socket adopted by a ``tcp_socket`` or a ``udp_socket``, by what
       ``SO_TYPE`` says, and released again
   * - :src:`include/c_ares_async/ext/asio/io_backend.hpp`
     - the one for Asio, with a ``posix::stream_descriptor`` and a ``steady_timer``
   * - :src:`include/c_ares_async/ext/asio/executor.hpp`
     - an executor of Asio's as one of Capy's. It has a service in the Asio context that is the
       ``capy::execution_context``, and keeps the context busy while Capy says that there is work
   * - :src:`include/c_ares_async/ext/asio/use_capy.hpp`
     - the completion token that makes an awaitable of Capy's out of an operation of Asio's, for the
       backend
   * - :src:`include/c_ares_async/ext/asio/capy_spawn.hpp`
     - the other way round, an operation of Asio's out of a coroutine of Capy's

No header but those in ``ext/asio`` brings anything of Asio's along, which the
``headers.self_contained`` test makes sure of. So a program that names nothing of Asio compiles
nothing of it.

.. _event-loops-anyhttp:

DNS over QUIC and DNS over HTTPS
--------------------------------

These are anyhttp's, which makes its sockets and timers itself, with a backend of its own for each
event loop, as this library does. The resolver hands it the one for its own loop, which it finds by
the executor its backend runs on: one of a ``corosio::io_context`` is Corosio's, and the
``asio_executor`` that :cpp:func:`make_asio_backend` runs on is Asio's. So a resolver on either has
them, and anyhttp's connections are on the same loop as c-ares' sockets. A resolver on a backend of
the program's own, on any other event loop, does not: its constructor throws
:cpp:type:`system_error` with ``errc::operation_not_supported``.

The tests
---------

Most of the tests are the same on either event loop, and every build runs them on both. They are
one program, ``c_ares_async_tests``, which has the resolver on the loop that the environment
variable ``C_ARES_ASYNC_TEST_EVENT_LOOP`` says, ``COROSIO`` or ``ASIO``, and which ctest runs twice:
the second time with ``asio/`` in front of the names, and the label ``asio`` (the first one has
``corosio``). :src:`test/event_loop_fixture.hpp` is where the two differ. What is about one of them
only, or about both at once, is in ``c_ares_async_tests_once``, which ctest runs once, and has a
file of its own: :src:`test/corosio/stop_test.cpp` for stop tokens, ``corosio::timeout()`` and what
happens to a context that goes first, and :src:`test/asio/capy_spawn_test.cpp` for completion tokens,
associated executors and cancellation slots.

The fake DNS server is on Asio in both: it serves UDP, TCP and TLS, and a second implementation of it
would only be a second thing to keep right. The tests on Corosio step its ``asio::io_context`` and
the resolver's ``corosio::io_context`` from the one thread that the test runs on, so they are as
deterministic as with one. Its DNS over QUIC and DNS over HTTPS are anyhttp's server, on the
resolver's loop: on Corosio's ``io_context``, or on Asio's, through anyhttp's ``asio_executor``.

.. _event-loop-constraints:

Constraints
-----------

* **A context may go with a resolver on it, but not with one that is launched.** Destroying a context
  destroys the frames that are suspended on it, and nothing is resumed or delivered. That takes a
  resolver that runs next to its lookups under ``when_any`` along. One that is launched is either in
  a frame that this destroys, and ends the program as it has not been joined, or in a frame that
  waits for a lookup of that very resolver: then the resolver holds the frame, which holds the
  resolver, and both leak.
* **capy::any_executor takes no strand.** Capy rules ``capy::strand`` out of its constructor, so
  that a ``strand<any_executor>`` can be made. The resolver keeps its executor in an
  ``any_executor``, so it has a constructor of its own for a ``capy::strand``, which puts the strand
  in under another type that forwards everything to it. Inside a coroutine there is no need for that,
  as what ``capy::this_coro::executor`` yields can be taken as it is. Asio's strands are no matter
  either, as they come in an ``any_io_executor``.
* **std::optional<c_ares_async::resolver> does not compile.** Capy's ``any_executor`` has a
  converting constructor whose constraint ends up asking for itself where ``std::optional`` asks
  whether a resolver converts to an executor. A ``std::unique_ptr`` works, and so does holding the
  resolver by value.
* **corosio::io_context::poll() does not ask the reactor.** It runs what is ready already; a
  socket that became readable in the meantime is not noticed. Stepping such a context by hand
  takes ``run_one_for()``, see :src:`test/event_loop_fixture.hpp`.
* **Corosio has nothing to print an endpoint with.** :src:`include/c_ares_async/formatter.hpp` is a
  ``std::formatter`` for it. It is not part of ``c_ares_async.hpp``, as it is for a program to have
  one, once, and it may have one already.
* **The installed package does not bring Capy and Corosio.** They are built from pinned sources here
  and have no package of their own yet. ``find_package(c_ares_async)`` takes the targets
  ``Boost::corosio`` and ``Boost::capy`` from a build that is part of the program's, and fails where
  they are not there. They have to be the commits that the library was built with, which the package
  configuration file names.
* **Capy and Corosio are position-independent code here,** so that the library can go into a shared
  one, and they with it; the tests make one. A build that brings its own Capy and Corosio has to see
  to that itself.
* **The pins do not move by themselves.** Both libraries are pre-release and change their API on
  ``develop`` without notice, so moving a pin is a commit of its own.
