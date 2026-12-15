# Basic TCP socket demo

Two standalone files for learning sockets. This is separate from the exchange client: it uses port 9002, echoes plain text, handles one client, and has no authentication or trading logic.

From the repository root, after the usual setup:

```sh
cmake -S . -B build
cmake --build build --config Release --target socket_demo_server socket_demo_client --parallel 2
```

Start the server in one terminal:

```sh
./build/socket_demo_server
```

Start the client in another:

```sh
./build/socket_demo_client
```

On Windows use `build/Release/socket_demo_server.exe` and `build/Release/socket_demo_client.exe`. Type text in the client and press Enter. The server prints it and echoes it; the client prints the reply. End client input with Ctrl+D on macOS/Linux, or Ctrl+Z then Enter on Windows. Restart the demo server for a new client.

Both programs expose `send_msg(text)` and `read_msg()`, using one global socket per process. Every message is a fixed 256-byte frame: at most 255 text bytes, then zero padding. `boost::asio::write` sends the complete frame; `boost::asio::read` waits for the complete frame. The zeros delimit the text inside the frame; they do not determine when Asio finishes reading. Embedded zero bytes are not supported as text.

Everything is synchronous. `connect` waits for connection establishment, `accept` waits for a client, `read_msg` waits for the next frame, and `send_msg` waits for the local write to finish. There are no callbacks or outgoing queues, and no call to `io.run()` is needed. Local write completion does not prove the other application has read the message.


## Asynchronous version

The separate `async_server.cpp` and `async_client.cpp` use the same port and frame format. Run either the synchronous or asynchronous server, not both at once.

```sh
cmake -S . -B build
cmake --build build --config Release --target socket_demo_async_server socket_demo_async_client --parallel 2
```

In separate terminals:

```sh
./build/socket_demo_async_server
./build/socket_demo_async_client
```

On Windows, the binaries are `build/Release/socket_demo_async_server.exe` and `build/Release/socket_demo_async_client.exe`.

`async_accept`, `async_connect`, `async_read` and `async_write` return immediately. Their callbacks run through `io.run()` after the operations complete. The global read buffer lives until the callback finishes. An outgoing queue keeps each write buffer alive and ensures only one composed write runs at a time.

`read_msg()` now schedules a read and handles the result in its callback; it cannot immediately return the received string. `async_read` completes after a full 256-byte frame, or an error. The client handles blocking terminal input on the main thread and runs `io.run()` on a networking thread. It uses `post` to transfer messages to that thread safely, rather than modifying the outgoing queue directly from both threads.

On end-of-input, the echo client waits for replies to submitted messages, then closes and joins its networking thread. It assumes an echo server that replies once per message; it has no response timeout. If the connection fails while the main thread waits for keyboard input, end stdin to exit. The server accepts one client and exits when it disconnects. Error handling is intentionally small for this learning example.
