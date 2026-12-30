# Complete Technical Documentation: C++20 Limit Order Book (LOB) Engine

---

## 1. Executive Summary

This project is a thread-safe, single-instrument **Limit Order Book (LOB) matching engine** written in standard **C++20** with zero external dependencies. It implements Price-Time Priority (FIFO) matching across five order types (`GoodTillCancel`, `FillAndKill`, `FillOrKill`, `Market`, `GoodForDay`), Level 2 (L2) market depth snapshot generation backed by per-level aggregate data, whole-book mutex synchronization via `std::mutex`, and a background Good-For-Day (GFD) expiry thread.

---

## 2. File-by-File Codebase Architecture

```
orderbook/
├── CMakeLists.txt                      # Build configuration (C++20, CMake 3.20+, -Wall -Wextra -Wpedantic -Werror)
├── .github/workflows/ci.yml            # Release CI (Linux + macOS) plus TSan and ASan+UBSan jobs (Linux)
├── README.md                           # Overview, verified benchmarks, before/after optimization summary
├── TECHNICAL_DOCUMENTATION.md          # Detailed implementation manual
├── include/orderbook/
│   ├── Usings.hpp                      # Primitive type aliases
│   ├── Constants.hpp                   # Constants::InvalidPrice
│   ├── Side.hpp                        # Buy / Sell enumeration
│   ├── OrderType.hpp                   # Order execution classification enum
│   ├── Order.hpp                       # Core Order class definition and pointer aliases
│   ├── OrderModify.hpp                 # Order modification payload
│   ├── TradeInfo.hpp                   # Per-side execution detail payload
│   ├── Trade.hpp                       # Matched bid/ask TradeInfo pair
│   ├── LevelInfo.hpp                   # L2 depth entry (Price + Quantity)
│   ├── OrderbookLevelInfos.hpp         # Consolidated L2 depth snapshot (Bids + Asks)
│   └── Orderbook.hpp                   # Primary LOB engine class interface
├── src/
│   ├── Orderbook.cpp                   # LOB matching logic, mutex synchronization & GFD worker thread
│   └── main.cpp                        # Demonstration CLI application
└── tests/
    ├── test_types.cpp                  # Active REQUIRE checks for core types & constants
    ├── test_orders.cpp                 # Active REQUIRE checks for Order state & exceptions
    ├── test_orderbook.cpp              # Functional, validation, regression, GFD & concurrency tests
    └── test_benchmark.cpp              # Hot-burst, deep-book mixed (batched p50/p95/p99) & per-op breakdown
```

### Key Types & Contracts
- `Usings.hpp`: `Price = std::int32_t`, `Quantity = std::uint32_t`, `OrderId = std::uint64_t`, `OrderIds = std::vector<OrderId>`.
- `Constants.hpp`: `Constants::InvalidPrice = std::numeric_limits<Price>::min()`.
- `Order.hpp`: `OrderPointer = std::shared_ptr<Order>`, `OrderPointers = std::list<OrderPointer>`. Methods: `Fill(Quantity)` (throws `std::logic_error` on overfill), `IsFilled()`, `GetFilledQuantity()`, `ToGoodTillCancel(Price)` (throws unless `OrderType::Market`).
- `OrderModify.hpp`: `ToOrderPointer(OrderType)` allocates a fresh `std::shared_ptr<Order>`.
- `Trade.hpp` & `TradeInfo.hpp`: `Trade` holds `bidTrade_` and `askTrade_`. Each side records its **own** order's limit price (`bid->GetPrice()`, `ask->GetPrice()`), not a single maker execution price.
- `Orderbook.hpp`:
  - `Orderbook()` schedules GFD pruning for 16:00 local time (+100 ms) via `DefaultNextPruneDelay()`.
  - `explicit Orderbook(std::function<std::chrono::system_clock::duration()> nextPruneDelay)` enables deterministic unit testing of the background pruning thread.
  - Copy and move operations are deleted.
  - `ordersPruneThread_` is declared **after** `ordersMutex_`, `nextPruneDelay_`, `shutdownConditionVariable_`, and `shutdown_` so all synchronization state is initialized before the worker thread starts.

---

## 3. Data Structures & Time Complexity Analysis

| Component | Data Structure | Purpose | Complexity |
| :--- | :--- | :--- | :--- |
| **Bids (`bids_`)** | `std::map<Price, OrderPointers, std::greater<Price>>` | Descending buy price levels | Lookup/Insert/Erase: O(log P); Best: O(1) |
| **Asks (`asks_`)** | `std::map<Price, OrderPointers, std::less<Price>>` | Ascending sell price levels | Lookup/Insert/Erase: O(log P); Best: O(1) |
| **Price Level FIFO (`OrderPointers`)** | `std::list<OrderPointer>` | Price-time priority queue | Push back / pop front / erase by iterator: O(1) |
| **Order Index (`orders_`)** | `std::unordered_map<OrderId, OrderEntry>` | Stores `{OrderPointer, OrderPointers::iterator}` | Lookup/Erase: O(1) average, O(N) worst-case |
| **Level Depth Cache (`data_`)** | `std::unordered_map<Price, LevelData>` | Aggregate remaining quantity and order count per price | Update/Read: O(1) average |

*P = distinct active price levels; K = price levels touched up to fill limit; N = total active resting orders.*

### Operation Complexities (Honest Breakdown)
- **`CancelOrder(OrderId)`:** Single `orders_.find()` + `erase(it)` (O(1) avg), `std::list::erase(iterator)` (O(1)), single `bids_.find(price)` / `asks_.find(price)` + `erase(levelIt)` if empty (**O(log P)**), and `UpdateLevelData()` (O(1) avg). **Overall: O(log P) average.**
- **`AddOrder(OrderPointer)`:** Validation + `orders_.contains()` (O(1) avg) + `std::map` insert/lookup (O(log P)) + `std::list::push_back()` (O(1)) + `orders_.insert()` (O(1) avg) + `MatchOrders()`.
- **`CanFullyFill()` (FOK):** Walks sorted `asks_` (for Buy) or `bids_` (for Sell), stopping immediately once `levelPrice` passes limit `price` or cumulative `data_.at(levelPrice).quantity_` covers `quantity` — **O(K)** average (no full unordered scan).
- **`GetOrderInfos()`:** Iterates `bids_` and `asks_` in sorted order and reads `data_.at(price).quantity_` directly — **O(P)** average (relies on the uncrossed-book invariant holding whenever `ordersMutex_` is unlocked).

---

## 4. Order Execution, Validation & Bug Fixes

- **Validation:** `AddOrderInternal()` rejects `nullptr`, `remainingQuantity == 0`, duplicate `OrderId`, and `Constants::InvalidPrice` on non-`Market` orders. `ModifyOrder()` rejects `quantity == 0` and `price == Constants::InvalidPrice` **before** touching the existing resting order.
- **`Market` orders:** If opposite side is non-empty, mutates in-place via `ToGoodTillCancel(worstAsk / worstBid)` using `*rbegin()` (unfilled remainder rests as GTC at that price); dropped if opposite side is empty.
- **`FillAndKill` (IOC):** Rejected if `!CanMatch()`. Any partially filled remainder left at `bids_.begin()->second.front()` or `asks_.begin()->second.front()` is cancelled via private `CancelOrderInternal()` (fixes the prior self-deadlock on non-recursive `ordersMutex_`).
- **`LevelData` integrity:** `MatchOrders()` erases empty `bids_`/`asks_` map nodes via saved iterators (`bidLevelIt`, `askLevelIt`) without unconditionally erasing `data_[price]`. `UpdateLevelData()` uses explicit `++data.count_` / `--data.count_` and erases `data_[price]` only when `count_ == 0`, preventing corruption when `bidPrice == askPrice` and only one side empties.
- **Lazy `Trades` allocation:** `MatchOrders()` returns `{}` immediately if either side is empty or `bestBid < bestAsk`, and constructs `Trades` without `reserve(orders_.size())` (eliminating the prior `orders_.size() * 32`-byte allocation on every call).
- **Atomic `ModifyOrder()`:** Holds `ordersMutex_` once across lookup, `CancelOrderInternal()`, and `AddOrderInternal(order.ToOrderPointer(orderType))` (loses FIFO time priority and resets `initialQuantity_` to `order.GetQuantity()`).

---

## 5. Concurrency, Synchronization & Shutdown

- **Whole-book locking:** All public operations (`AddOrder`, `CancelOrder`, `ModifyOrder`, `Size`, `GetOrderInfos`) and background pruning acquire `mutable std::mutex ordersMutex_`.
- **GFD pruning thread (`ordersPruneThread_`):** Uses `shutdownConditionVariable_.wait_for(ordersLock, till, [this] { return shutdown_.load(std::memory_order_acquire); })` to guard against spurious wakeups, then collects and cancels `OrderType::GoodForDay` orders inside the same lock scope.
- **Shutdown (`~Orderbook()`):** Acquires `ordersMutex_` while executing `shutdown_.store(true, std::memory_order_release)` (preventing lost-wakeup hangs), calls `notify_one()`, and joins `ordersPruneThread_`.

---

## 6. Memory Management

- `Order` instances are heap-allocated via `std::make_shared<Order>` (`std::shared_ptr<Order>`).
- Containers use default STL allocators (`std::map`, `std::list`, `std::unordered_map`, `std::vector`).
- There is **no** custom memory pool, slab/arena allocator, freelist, intrusive list, `std::pmr`, or cache-line alignment (`alignas(64)`).

---

## 7. Benchmark & Performance Profile

Measured on **Apple M4 (`arm64`)**, **AppleClang 14.0.3**, **Release (`-O3 -DNDEBUG`)**, across **3 consecutive runs** of `./build/test_benchmark` (plus one 1M-op check):

- **Threads:** 1 caller thread (`ordersPruneThread_` idle)
- **DCE protection:** Every returned `Trade` is hashed into a `uint64_t` checksum written to a `volatile` sink (`605236018565` for A; `83669117545777` for B/C at 250k; `335194234307018` at 1M).
- **Timer resolution:** Latency distributions use **100-op batches** to amortize Apple M4's ~41.7 ns `steady_clock` tick to ~0.42 ns/op.

| Benchmark | Throughput (3-Run Range / Median) | Mean Latency | Batched p50 / p95 / p99 (Median Run) |
| :--- | :--- | :--- | :--- |
| **C: Deep-book mixed 250k w/ `make_shared`** (`50k→68.4k` resting, `2k` levels) | 4.52M – 7.44M ops/sec (**5.90M**) | 134.5 – 221.2 ns (**169.5 ns**) | 138.5 / 367.9 / 465.0 ns/op |
| **B: Deep-book mixed 250k, pre-allocated** (`50k→68.4k` resting, `2k` levels) | 6.78M – 6.83M ops/sec (**6.79M**) | 146.4 – 147.4 ns (**147.3 ns**) | 138.3 / 257.5 / 305.8 ns/op |
| **A: Legacy hot-cache 100k GTC burst** (`20` levels, avg `~6k` resting) | 9.46M – 9.59M ops/sec (**9.58M**) | 104.3 – 105.7 ns (**104.4 ns**) | *(10.4–10.6 ms burst)* |
| **1M-op deep-book check (C / B)** (`50k→126.1k` resting, `519,412` trades) | **6.05M** (C) / **5.60M** (B) ops/sec | 165.4 / 178.4 ns | C: 100.4 / 445.0 / 767.5 ns/op |

**Benchmark D — Per-Operation Breakdown on a `100,000`-Order Book (`10,000` non-crossing ops each, pre-allocated):**
- `AddOrder` (non-crossing): `74.4 – 86.2 ns/op` (down from `2,175 ns/op` before removing `trades.reserve(orders_.size())`)
- `ModifyOrder` (non-crossing): `93.6 – 103.6 ns/op` (down from `2,684 ns/op`)
- `CancelOrder`: `37.5 – 42.7 ns/op` (down from `51.4 ns/op`)

### Before vs. After Removing `trades.reserve(orders_.size())`
- Deep-book mixed 250k w/ `make_shared`: `715.7K` → `5.90M ops/sec` median (~8.2×)
- Deep-book mixed 250k pre-allocated: `749.8K` → `6.79M ops/sec` median (~9.1×)

To reproduce:
```bash
cmake -B build -S . -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release
ctest --test-dir build --output-on-failure
./build/test_benchmark          # or ./build/test_benchmark 1000000
```

---

## 8. Comparison vs. Production HFT Matching Engines

| Feature | This Implementation | Production Low-Latency Engine |
| :--- | :--- | :--- |
| **Synchronization** | Coarse-grained `std::mutex` + background GFD thread | Single-threaded pinned matching core fed by lock-free SPSC ring buffers |
| **Memory Allocation** | Heap (`std::make_shared`, default STL node allocators) | Pre-allocated object pools / arenas (zero hot-path allocations) |
| **Price Levels** | `std::map` (Red-Black Trees) | Flat contiguous arrays / direct-indexed tick tables |
| **Level Queues** | `std::list<OrderPointer>` | Intrusive doubly-linked lists in pre-allocated storage |
| **Hardware Alignment** | Default compiler alignment | `alignas(64)` cache-line separation |
| **Order Book Operations** | `CancelOrder` O(log P) avg; `GetOrderInfos` O(P) avg | O(1) cancel via direct pointer + flat tick array; incremental L2 delta updates |
