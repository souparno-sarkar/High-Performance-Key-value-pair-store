# High-Performance Key-Value Pair Store

## Description
A multi-threaded, high-performance Key-Value database built from scratch in modern C++. Features a memory-aligned Robin Hood Hash Table, Read-Write locking for concurrent throughput, and a continuous TCP/IP POSIX socket pipeline for batched network processing.

## Problem Statement & Need
In the modern landscape of high-frequency trading, real-time gaming, and massive web applications, data retrieval speed is everything. Traditional relational databases (like PostgreSQL) or heavy disk-based stores are often too slow for ultra-low latency use cases. They carry immense overhead from SQL parsing, B-Tree disk traversals, and complex ACID locking mechanisms.

There is a critical need for bare-metal, memory-first database engines that can handle hundreds of thousands of operations per second. This project was built from scratch to solve the problem of latency—providing a deeply optimized, in-memory Key-Value store capable of functioning as an ultra-fast caching layer or session manager.

## The Core Goal
The absolute primary goal of this project is to **maximize look-up speed and throughput**. Every architectural decision—from the way memory is allocated in the CPU cache, to how multiple threads access data simultaneously, to how network packets are parsed in batches—was engineered to keep look-up times strictly $O(1)$ and minimize network blocking.

## The Engineering Pipeline
This database operates on a highly optimized, multi-stage pipeline:

1. **Network Ingestion:** A client sends a massive chunk of pipelined commands over a raw TCP/IP socket.
2. **Batch Processing:** The server reads the stream of bytes, cleanses OS-specific carriage returns (`\r\n`), and writes the raw input to a text file (simulating a Write-Ahead Log).
3. **Concurrency Engine:** Commands are dispatched to the Hash Table. Reader threads acquire shared locks to process `GET` commands simultaneously, while writer threads acquire unique locks for `INSERT`/`DELETE`.
4. **Memory Engine:** Data is stored and retrieved from the memory-aligned Robin Hood Hash Table.
5. **Network Response:** The stacked output results are blasted back over the network to the client in a single batched payload.

## The Memory Engine: Hashing & Collision Resolution
To achieve extreme speed, standard library abstractions (`std::unordered_map`) were discarded in favor of a custom memory architecture.

### Open Addressing vs. Separate Chaining
* **Separate Chaining (The Standard Approach):** Handles collisions by attaching a linked list (`std::list`) to each array index.
* **Open Addressing (Our Approach):** Stores all elements directly inside a single, contiguous array (`std::vector`).
* **Why we prefer Open Addressing (CPU Cache Locality):** Fetching data from main RAM is incredibly slow. CPUs prefer to load contiguous blocks of memory into the ultra-fast L1/L2 cache. Linked lists scatter memory randomly across the RAM, causing "cache misses." Open Addressing guarantees contiguous memory, resulting in blazing-fast CPU cache hits.

### Robin Hood Hashing vs. Linear Probing
Because Open Addressing stores everything in one array, we must handle collisions by finding the next available empty slot.

* **Linear Probing:** If a slot is taken, it just moves to the next one (`index + 1`).
  * *Disadvantage:* It suffers from **Primary Clustering**. As the table fills up, long blocks of occupied slots form. If a key hashes into a cluster, it has to step through hundreds of elements, degrading lookup performance from $O(1)$ to $O(N)$.
* **Robin Hood Hashing:** Steals from the "rich" and gives to the "poor." It tracks the Probe Sequence Length (PSL)—how far an element is from its ideal hash index. If a new element has a higher PSL than the element currently occupying a slot, it swaps them.
  * *Advantage:* This drastically reduces the maximum search distance. It prevents primary clustering and guarantees that even under a heavy load (e.g., 60% capacity), the variance in look-up times remains flat and strictly $O(1)$.

## OS Concurrency: Read-Write Locks
A fast data structure is useless if a network server crashes when two users connect at once. To scale throughput safely, we implemented OS-level concurrency mechanisms.

Instead of a standard `std::mutex` (which creates a massive bottleneck by locking out *everyone* while one person uses the database), this engine uses **Read-Write Locks** (`std::shared_mutex`).

* **Shared Lock (Readers):** Thousands of clients can execute `GET` commands at the exact same microsecond, running completely in parallel.
* **Unique Lock (Writers):** When a client issues an `INSERT` or `DELETE`, the engine safely pauses new reads, applies the mutation without corrupting the `std::vector`, and instantly unlocks.

## The Server: Continuous TCP/IP POSIX Sockets
This engine does not rely on heavy HTTP frameworks. It interacts directly with the networking hardware using low-level Unix file descriptors (`socket()`, `bind()`, `listen()`, `accept()`).

* **The Continuous Loop:** The server runs an infinite `while(true)` event loop, keeping the physical port `8088` open 24/7 to actively scoop bytes out of the OS network buffer in real-time.
* **Network Pipelining:** Sending 10,000 separate network requests is slow. This server supports enterprise-grade **Pipelining**. A client can pipe a massive 10GB text file of database commands over `netcat`. The server buffers the entire chunk, processes the multiline string internally, and returns the massive output file in one physical network round-trip.

## Tech Stack
* **Language:** Modern C++ (C++17 / C++20)
* **Data Structures:** Custom memory-aligned vectors, Robin Hood Open Addressing
* **Concurrency:** `<shared_mutex>`, `<mutex>`, `<thread>`
* **Networking:** Low-level POSIX Sockets (`<sys/socket.h>`, `<netinet/in.h>`)
* **Environment:** Linux / Unix / WSL

## Real-Life Applications
Systems engineered exactly like this one power the backbone of the modern internet:

* **In-Memory Caches:** Systems like Redis or Memcached use these exact mechanics to store frequently accessed web data, reducing load on main SQL databases.
* **Gaming Servers:** Real-time multiplayer games use fast KV stores to hold active player coordinates and session states where milliseconds matter.
* **High-Frequency Trading:** Financial systems use zero-allocation, cache-aligned hash tables to look up stock ticker states instantly.

## Classical Databases vs. This High-Performance Server

| Feature | Classical DB (e.g., PostgreSQL / MySQL) | This Engine (High-Performance KV) |
| :--- | :--- | :--- |
| **Storage Medium** | Disk / SSD (B-Tree Structures) | Main Memory / CPU Cache (Hash Array) |
| **Parsing Overhead**| Heavy SQL query parsing & execution plans | Raw string extraction & chunk pipelining |
| **Speed** | Milliseconds | Microseconds |
| **Best For** | Complex relational queries, strict ACID durability | Ultra-fast key lookups, caching, session states |

## Future Optimizations
While the current engine is highly performant, future roadmap milestones include:

1. **Asynchronous I/O (`epoll`):** Transitioning from Blocking POSIX `accept()` to a Linux `epoll` event loop. This will allow the engine to hold 10,000+ idle client connections simultaneously on a single thread without blocking.
2. **Custom Arena Allocators:** Replacing standard `std::string` and `std::vector` memory requests with a custom memory pool (or `std::pmr`) to bypass the operating system's slow `malloc` / `new` calls.
3. **Crash Recovery Bootstrap:** Upgrading the Write-Ahead Log (WAL) to automatically parse the `ip.txt` file upon server restart, rebuilding the hash table in memory to survive power failures.
