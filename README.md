# C++20 Limit Order Book Engine

![CI](https://github.com/nithinvenkatesh21/orderbook/actions/workflows/ci.yml/badge.svg)
![C++20](https://img.shields.io/badge/C%2B%2B-20-blue.svg)

A thread-safe, single-instrument limit order book (LOB) matching engine implemented in standard C++20 with price-time (FIFO) priority, five order types, whole-book mutex synchronization, and a background Good-For-Day (GFD) expiry thread.

> **Scope note:** This project uses standard C++20 STL containers (`std::map`, `std::list`, `std::unordered_map`, `std::shared_ptr`) and a single whole-book `std::mutex`. It does **not** implement lock-free ring buffers, custom memory pools/arenas, cache-line padding, or network feed parsers.

---

## Key Features

- **Order Types Supported (`enum class OrderType`):**
  - **`GoodTillCancel` (GTC):** Standard price-time priority resting limit order.
  - **`Market`:** Converted in-place to `GoodTillCancel` at the worst opposite price (`*asks_.rbegin()` / `*bids_.rbegin()`) when opposite liquidity exists (unfilled remainder rests at that price); dropped if the opposite side is empty.
  - **`FillAndKill` (FAK / IOC):** Rejected if it cannot cross top-of-book (`CanMatch()`); otherwise matches available liquidity immediately and cancels any unfilled remainder via `CancelOrderInternal()`.
  - **`FillOrKill` (FOK):** Checked in price order against opposite-side levels (`CanFullyFill()`) before insertion; fills in full immediately or cancels with zero fill.
  - **`GoodForDay` (GFD):** Rests like GTC and is pruned by a dedicated background `std::thread` at 16:00 local time (+100 ms), using a predicate `wait_for` loop and mutex-synchronized destructor shutdown.
- **Data Structures & Complexity (P = active price levels, K = levels touched up to fill limit, N = active orders):**
  - Price levels: `std::map<Price, OrderPointers, std::greater<Price>>` (bids) and `std::map<Price, OrderPointers, std::less<Price>>` (asks) — O(log P) lookup/insert/erase, O(1) top-of-book access.
  - Per-level FIFO queue: `std::list<OrderPointer>` — O(1) tail push, front pop, and iterator erase.
  - Order index: `std::unordered_map<OrderId, OrderEntry>` storing `{OrderPointer, OrderPointers::iterator}` — O(1) average lookup + O(1) `std::list::erase`. **Full `CancelOrder()` is O(log P) average** (single `std::map::find()` + `erase(it)` on empty level).
  - Level depth cache: `std::unordered_map<Price, LevelData>` (updated on add/match/cancel). Used by both `CanFullyFill()` (early-exit ordered walk in **O(K)** average) and `GetOrderInfos()` (**O(P)** average, relying on the uncrossed-book invariant).
- **Thread Safety & Validation:**
  - Whole-book synchronization via a single `mutable std::mutex` (`ordersMutex_`) with `std::scoped_lock`, `std::unique_lock`, `std::condition_variable`, and `std::atomic<bool>`.
  - `ModifyOrder()` performs lookup, cancel, and re-insert atomically under a single lock acquisition (loses FIFO time priority on modify).
  - Rejects `nullptr` orders, zero-quantity orders/modifies (preserving existing order on invalid modify), duplicate `OrderId`, and `Constants::InvalidPrice` on non-`Market` orders/modifies.
  - `MatchOrders()` returns `{}` immediately when the book is empty or uncrossed and allocates `Trades` lazily (zero heap allocation on non-crossing inserts).
  - `Trade` records each order's own limit price on `bidTrade_` and `askTrade_` (`TradeInfo`), not a single maker execution price.
- **Zero External Dependencies:** Pure C++20 standard library and CMake 3.20+.

---

## Performance Benchmarks

Measured on **Apple M4 (`arm64`)**, **AppleClang 14.0.3**, **Release (`-O3 -DNDEBUG`)**, across **3 consecutive runs** of `./build/test_benchmark` (plus one 1M-op check):

- **Threads:** 1 caller thread (background GFD prune thread idle)
- **DCE protection:** Every returned `Trade` (`bidTrade.orderId`, `askTrade.price`, `bidTrade.quantity`) is folded into a `uint64_t` checksum written to a `volatile` sink (`605236018565` for A, `83669117545777` for B/C at 250k, `335194234307018` at 1M).
- **Timer resolution:** Latency distributions use **100-op batches** (`2,500` samples at 250k; `10,000` at 1M) so Apple M4's ~41.7 ns `steady_clock` tick yields ~0.42 ns effective per-op resolution.
- **Not measured:** `Market`/`FAK`/`FOK`/`GFD` throughput, `GetOrderInfos()` snapshots, or multi-threaded lock contention.

### Current Results (After Removing `trades.reserve(orders_.size())`)

| Benchmark | Throughput (3-Run Range / Median) | Mean Latency | Batched p50 / p95 / p99 (Median Run) |
| :--- | :--- | :--- | :--- |
| **C: Deep-book mixed 250k w/ `make_shared`** (`50k→68.4k` resting, `2k` levels, 60/20/20) | 4.52M – 7.44M ops/sec (**5.90M**) | 134.5 – 221.2 ns (**169.5 ns**) | 138.5 / 367.9 / 465.0 ns/op |
| **B: Deep-book mixed 250k, pre-allocated** (`50k→68.4k` resting, `2k` levels, 60/20/20) | 6.78M – 6.83M ops/sec (**6.79M**) | 146.4 – 147.4 ns (**147.3 ns**) | 138.3 / 257.5 / 305.8 ns/op |
| **A: Legacy hot-cache 100k GTC burst** (`20` levels `100`–`119`, avg `~6k` resting, pre-allocated) | 9.46M – 9.59M ops/sec (**9.58M**) | 104.3 – 105.7 ns (**104.4 ns**) | *(10.4–10.6 ms burst)* |
| **1M-op deep-book check (C / B)** (`50k→126.1k` resting, `519,412` trades) | **6.05M** (C) / **5.60M** (B) ops/sec | 165.4 / 178.4 ns | C: 100.4 / 445.0 / 767.5 ns/op |

**Benchmark D — Per-Operation Breakdown on a `100,000`-Order Book (`10,000` non-crossing ops each, pre-allocated):**
- `AddOrder` (non-crossing): **74.4 – 86.2 ns/op**
- `ModifyOrder` (non-crossing): **93.6 – 103.6 ns/op**
- `CancelOrder`: **37.5 – 42.7 ns/op**

### Before vs. After Optimization Impact
Originally, `MatchOrders()` called `trades.reserve(orders_.size())` (`sizeof(Trade) = 32` bytes), allocating up to `orders_.size() * 32` bytes (`3.2 MB` at 100k resting orders) on every `AddOrder()` call even when zero trades executed. Replacing that with an early uncrossed return + lazy `Trades` growth, ordered `CanFullyFill()`, `data_`-backed `GetOrderInfos()`, and single `std::map::find()`/`erase(it)` in `CancelOrderInternal()` yielded:

| Metric | Before | After | Speedup |
| :--- | ---: | ---: | ---: |
| `AddOrder` non-crossing (100k book) | 2,175 ns/op | 74.4 – 86.2 ns/op | ~25–29× |
| `ModifyOrder` non-crossing (100k book) | 2,684 ns/op | 93.6 – 103.6 ns/op | ~26–29× |
| `CancelOrder` (100k+ book) | 51.4 ns/op | 37.5 – 42.7 ns/op | ~1.2–1.4× |
| Deep-book mixed 250k w/ `make_shared` | 715.7K ops/sec (~1.40 µs) | 5.90M ops/sec median (169.5 ns) | ~8.2× |
| Deep-book mixed 250k, pre-allocated | 749.8K ops/sec (~1.33 µs) | 6.79M ops/sec median (147.3 ns) | ~9.1× |

Run locally (optional arg overrides mixed-workload op count):
```bash
cmake -B build -S . -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release
./build/test_benchmark          # or ./build/test_benchmark 1000000
```

---

## Architecture Overview

```
                          +----------------------------+
                          |      Orderbook Engine      |
                          |   (mutable std::mutex)     |
                          +----------------------------+
                                        |
           +----------------------------+----------------------------+
           |                                                         |
           v                                                         v
+----------------------+                                 +----------------------+
|     Bids (Buys)      |                                 |     Asks (Sells)     |
| std::map<Price,      |                                 | std::map<Price,      |
|   OrderPointers,     |                                 |   OrderPointers,     |
|   std::greater<Price>|                                 |   std::less<Price>>  |
+----------------------+                                 +----------------------+
| 101 -> [O4]          |                                 | 103 -> [O3]          |
| 100 -> [O5]          |                                 | 104 -> [O2]          |
|  99 -> [O6]          |                                 | 105 -> [O1]          |
+----------------------+                                 +----------------------+
           |                                                         |
           +----------------------------+----------------------------+
                                        |
                                        v
            +-------------------------------------------------------+
            |                     Side Indexes                      |
            +-------------------------------------------------------+
            | orders_: std::unordered_map<OrderId, OrderEntry>      |
            | data_  : std::unordered_map<Price, LevelData>         |
            +-------------------------------------------------------+
```

---

## Build, Test & CI

### Prerequisites
- C++20 compiler (GCC 10+, Clang 13+, or MSVC 2019+)
- CMake 3.20+

### Quick Start
```bash
# Release build (-O3 -DNDEBUG) + full test suite
cmake -B build -S . -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release
ctest --test-dir build --output-on-failure

# Demo CLI
./build/orderbook_app
```

All test executables (`test_types`, `test_orders`, `test_orderbook`) use active `REQUIRE(...)` checks rather than `assert()`, so every assertion stays enforced in `-DNDEBUG` Release builds.

### Test & Sanitizer Coverage
- **`tests/test_types.cpp` & `tests/test_orders.cpp`:** core type constants, `Order` fills/exceptions, `Market` conversion, `OrderModify`, `Trade`.
- **`tests/test_orderbook.cpp`:**
  - GTC matching, partial fill & cancel, crossing `ModifyOrder`, duplicate `OrderId`, missing IDs, FIFO priority
  - `Market` (empty-book drop, multi-level sweep, excess resting as GTC at worst opposite price)
  - `FillAndKill` (non-crossing reject, cross-price & same-price partial fills, ask-side partial fill, post-cancel `data_` integrity)
  - `FillOrKill` (empty/short depth reject, multi-level buy & sell fills, same-price partial-fill `LevelData` regression test)
  - `GoodForDay` pruning (injectable prune delay + 50× rapid construct/destroy lost-wakeup check)
  - Input validation (`nullptr`, zero-quantity orders/modifies preserving resting orders, `InvalidPrice` limit orders) & `GetOrderInfos()` ordering/volume check
  - `TestConcurrentModifyVsCancelAtomicity` (500 rounds checking no order resurrection)
  - `TestConcurrentMixedWorkload` (4 threads × 2,000 mixed ops + post-quiescence uncrossed/positive-depth checks)
  - `TestConcurrentSnapshotConsistency` (concurrent writer + reader checking sorted, uncrossed, positive-depth snapshots)
- **GitHub Actions CI (`.github/workflows/ci.yml`):** Release build & `ctest` on `ubuntu-latest` and `macos-latest`, plus Debug **ThreadSanitizer** (`-fsanitize=thread`) and **ASan+UBSan** (`-fsanitize=address,undefined`) jobs on `ubuntu-latest`. Locally verified clean on macOS `arm64` under both sanitizers.

---

## Code Example

```cpp
#include <iostream>
#include "orderbook/Orderbook.hpp"

using namespace orderbook;

int main() {
    Orderbook book;

    // Add Limit Sell Order: 50 units at 104
    auto sellOrder = std::make_shared<Order>(OrderType::GoodTillCancel, 1, Side::Sell, 104, 50);
    book.AddOrder(sellOrder);

    // Add Limit Buy Order: 50 units at 104 -> Triggers instant match
    auto buyOrder = std::make_shared<Order>(OrderType::GoodTillCancel, 2, Side::Buy, 104, 50);
    Trades trades = book.AddOrder(buyOrder);

    for (const auto& trade : trades) {
        std::cout << "Executed Trade: " << trade.GetBidTrade().quantity
                  << " units @ " << trade.GetBidTrade().price << "\n";
    }

    return 0;
}
```
