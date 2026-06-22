# Brave: A High-Concurrency Linux Web Server

Brave is a high-performance, bare-metal HTTP web server built entirely from scratch in C++20. This project bypasses standard user-space web frameworks, interacting directly with Linux kernel networking primitives to achieve massive concurrency, zero-copy file transfers, and zero memory fragmentation.

## 🚀 Performance Benchmarks
Under a simulated DDoS-style load of **1,000 simultaneous concurrent connections** via ApacheBench (`ab`), this server achieved:
* **Throughput:** 22,000+ Requests Per Second (RPS)
* **Reliability:** 0 Failed Requests / 0 Dropped Connections
* **Tail Latency (P100):** < 85ms for the absolute longest request in the queue.

## 🧠 Core Architecture & Features

* **Linux `epoll` Multiplexer:** Utilizes Edge-Triggered (`EPOLLET`) mode to bypass blocking I/O constraints, draining socket buffers rapidly and efficiently.
* **Multithreaded Reactor Pattern:** A non-blocking main event loop dispatches connections to a custom-built Thread Pool using condition-variable synchronized task queues.
* **O(1) Lock-Free Event Routing:** Leverages Linux `epoll_event.data.ptr` memory mapping to pass raw object pointers directly through the kernel, completely eliminating global map lock contention during event lookups.
* **Zero-Copy File Transmission:** Utilizes the Linux `sendfile()` system call to pipe static files directly from the hard drive (VFS) to the Network Interface Card (NIC), bypassing user-space RAM copying entirely.
* **Zero Memory Fragmentation:** Parses raw TCP streams using persistent, pre-allocated `std::vector<char>` buffers bound to `std::shared_ptr` lifetimes, eliminating heap allocator contention (`malloc` locks) and Use-After-Free vulnerabilities.

## 🛠️ Prerequisites
* **OS:** Linux (Requires Linux-specific headers like `<sys/epoll.h>` and `<sys/sendfile.h>`)
* **Compiler:** GCC or Clang with C++20 support.

## ⚙️ Build and Run

1. Clone the repository:
```bash
git clone https://github.com/SmithinJRaj/Bravo-Web-Server
cd Bravo-Web-Server
```

2. Compile the server using the maximum optimization flag (`-O3`):
```bash
g++ -O3 -std=c++20 main.cpp -o server -pthread
```

3. Create a dummy file to test the zero-copy route:
```bash
echo "<h1>Zero-Copy Transmission Successful</h1>" > index.html
```

4. Run the executable:
```bash
./server
```

## 🌐 API Routes

By default, the server listens on port `8080` and supports the following routes:

* `GET /` : Returns a standard HTML greeting.
* `GET /api` : Returns a JSON payload with the appropriate `application/json` headers.
* `GET /file` : Triggers the `sendfile()` zero-copy protocol to stream `index.html` from disk.
* `GET /*` : Returns a standard 404 Not Found response for all other URIs.

## 🧪 Load Testing
To verify the performance on your own hardware, install `apache2-utils` and run:
```bash
ab -k -c 1000 -n 50000 http://localhost:8080/
```