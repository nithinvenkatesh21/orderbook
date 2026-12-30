#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <iomanip>
#include <iostream>
#include <string>
#include <vector>

#include "orderbook/Orderbook.hpp"

using namespace orderbook;

namespace {

inline void AccumulateTrades(const Trades& trades, size_t& tradeCount, uint64_t& checksum) {
    tradeCount += trades.size();
    for (const auto& t : trades) {
        const auto& bid = t.GetBidTrade();
        const auto& ask = t.GetAskTrade();
        checksum += bid.orderId ^ (static_cast<uint64_t>(ask.price) << 16) ^ bid.quantity;
    }
}

std::vector<OrderPointer> BuildGtcOrders(size_t numOrders, OrderId startId) {
    std::vector<OrderPointer> orders;
    orders.reserve(numOrders);

    for (size_t i = 0; i < numOrders; ++i) {
        const OrderId id = startId + i;
        const Side side = (i % 2 == 0) ? Side::Buy : Side::Sell;
        const Price price = 100 + static_cast<Price>(i % 20); // Price levels 100..119
        const Quantity quantity = 10 + static_cast<Quantity>(i % 50);

        orders.push_back(std::make_shared<Order>(OrderType::GoodTillCancel, id, side, price, quantity));
    }

    return orders;
}

double Percentile(const std::vector<double>& sortedSamples, double p) {
    if (sortedSamples.empty()) {
        return 0.0;
    }
    const double idx = (p / 100.0) * static_cast<double>(sortedSamples.size() - 1);
    const auto lo = static_cast<size_t>(std::floor(idx));
    const auto hi = static_cast<size_t>(std::ceil(idx));
    const double frac = idx - static_cast<double>(lo);
    return sortedSamples[lo] * (1.0 - frac) + sortedSamples[hi] * frac;
}

void PrintBatchLatencySummary(std::vector<double>& batchPerOpNs, size_t batchSize) {
    std::sort(batchPerOpNs.begin(), batchPerOpNs.end());
    double sum = 0.0;
    for (double v : batchPerOpNs) {
        sum += v;
    }
    const double mean = sum / static_cast<double>(batchPerOpNs.size());

    std::cout << std::fixed << std::setprecision(1)
              << "  Batched (" << batchSize << " ops/sample, " << batchPerOpNs.size() << " samples):\n"
              << "    Mean:                 " << mean << " ns/op\n"
              << "    p50 (Median):         " << Percentile(batchPerOpNs, 50.0) << " ns/op\n"
              << "    p95:                  " << Percentile(batchPerOpNs, 95.0) << " ns/op\n"
              << "    p99:                  " << Percentile(batchPerOpNs, 99.0) << " ns/op\n"
              << "    Max:                  " << batchPerOpNs.back() << " ns/op\n";
}

double RunLegacyHotBurst(size_t numOrders) {
    // Warmup pass (excluded from measurement)
    {
        Orderbook warmupBook;
        auto warmupOrders = BuildGtcOrders(10000, 1);
        size_t wTrades = 0;
        uint64_t wChecksum = 0;
        for (const auto& order : warmupOrders) {
            AccumulateTrades(warmupBook.AddOrder(order), wTrades, wChecksum);
        }
        volatile uint64_t sink = wChecksum;
        (void)sink;
    }

    Orderbook book;
    auto orders = BuildGtcOrders(numOrders, 1);

    size_t matchedIncoming = 0;
    size_t totalTrades = 0;
    uint64_t checksum = 0;

    const auto startTime = std::chrono::steady_clock::now();
    for (size_t i = 0; i < numOrders; ++i) {
        auto trades = book.AddOrder(orders[i]);
        if (!trades.empty()) {
            ++matchedIncoming;
        }
        AccumulateTrades(trades, totalTrades, checksum);
    }
    const auto endTime = std::chrono::steady_clock::now();

    volatile uint64_t sink = checksum;
    const double durationMs = std::chrono::duration<double, std::milli>(endTime - startTime).count();
    const double opsPerSec = static_cast<double>(numOrders) / (durationMs / 1000.0);
    const double avgLatencyNs = (durationMs * 1000000.0) / static_cast<double>(numOrders);

    std::cout << "====================================================\n";
    std::cout << "  BENCHMARK A: HOT-CACHE BURST (LEGACY 100K GTC)\n";
    std::cout << "  20 levels (100-119), pre-allocated Order pointers\n";
    std::cout << "====================================================\n";
    std::cout << "  Total Orders:           " << numOrders << "\n";
    std::cout << "  Matched Incoming:       " << matchedIncoming << " (resting: " << (numOrders - matchedIncoming) << ")\n";
    std::cout << "  Total Trades Executed:  " << totalTrades << "\n";
    std::cout << "  Resting Orders at End:  " << book.Size() << "\n";
    std::cout << "  Trade Checksum (sink):  " << sink << "\n";
    std::cout << "  Elapsed Time:           " << std::fixed << std::setprecision(3) << durationMs << " ms\n";
    std::cout << "  Throughput:             " << std::fixed << std::setprecision(0) << opsPerSec << " ops/sec\n";
    std::cout << "  Mean Latency:           " << std::fixed << std::setprecision(1) << avgLatencyNs << " ns/op\n";
    std::cout << "====================================================\n\n";

    return opsPerSec;
}

double RunDeepMixedWorkload(size_t numOps, size_t prefillOrders, size_t numLevels, bool includeAlloc, const char* title) {
    constexpr size_t kBatchSize = 100;

    Orderbook book;
    for (size_t i = 0; i < prefillOrders; ++i) {
        const Side side = (i % 2 == 0) ? Side::Buy : Side::Sell;
        const Price price = (side == Side::Buy)
                                ? static_cast<Price>(10000 - 1 - (i % (numLevels / 2)))
                                : static_cast<Price>(10000 + 1 + (i % (numLevels / 2)));
        book.AddOrder(std::make_shared<Order>(
            OrderType::GoodTillCancel, i + 1, side, price, 10 + static_cast<Quantity>(i % 50)));
    }

    std::vector<OrderPointer> orders;
    if (!includeAlloc) {
        orders.reserve(numOps);
        for (size_t i = 0; i < numOps; ++i) {
            const Side side = (i % 2 == 0) ? Side::Buy : Side::Sell;
            const int offset = static_cast<int>((i * 2654435761u) % numLevels) - static_cast<int>(numLevels / 2);
            const Price price = static_cast<Price>(10000 + offset);
            orders.push_back(std::make_shared<Order>(
                OrderType::GoodTillCancel, prefillOrders + i + 1, side, price, 10 + static_cast<Quantity>(i % 50)));
        }
    }

    std::vector<double> batchPerOpNs;
    batchPerOpNs.reserve(numOps / kBatchSize + 1);

    size_t totalTrades = 0;
    uint64_t checksum = 0;
    auto batchStart = std::chrono::steady_clock::now();
    const auto overallStart = batchStart;

    for (size_t i = 0; i < numOps; ++i) {
        const OrderId id = prefillOrders + i + 1;
        switch (i % 10) {
            case 0:
            case 1:
            case 2:
            case 3:
            case 4:
            case 5: {
                OrderPointer order;
                if (includeAlloc) {
                    const Side side = (i % 2 == 0) ? Side::Buy : Side::Sell;
                    const int offset = static_cast<int>((i * 2654435761u) % numLevels) - static_cast<int>(numLevels / 2);
                    const Price price = static_cast<Price>(10000 + offset);
                    order = std::make_shared<Order>(
                        OrderType::GoodTillCancel, id, side, price, 10 + static_cast<Quantity>(i % 50));
                } else {
                    order = orders[i];
                }
                AccumulateTrades(book.AddOrder(std::move(order)), totalTrades, checksum);
                break;
            }
            case 6:
            case 7:
                if (id > 100) {
                    book.CancelOrder(id - 50);
                }
                break;
            case 8:
            case 9:
                if (id > 200) {
                    const Side side = (i % 2 == 0) ? Side::Buy : Side::Sell;
                    const int offset = static_cast<int>((i * 1140071481u) % numLevels) - static_cast<int>(numLevels / 2);
                    AccumulateTrades(
                        book.ModifyOrder(OrderModify{
                            id - 100, side, static_cast<Price>(10000 + offset), 15 + static_cast<Quantity>(i % 40)}),
                        totalTrades,
                        checksum);
                }
                break;
        }

        if ((i + 1) % kBatchSize == 0) {
            const auto batchEnd = std::chrono::steady_clock::now();
            const double batchNs = std::chrono::duration<double, std::nano>(batchEnd - batchStart).count();
            batchPerOpNs.push_back(batchNs / static_cast<double>(kBatchSize));
            batchStart = batchEnd;
        }
    }

    const auto overallEnd = std::chrono::steady_clock::now();
    volatile uint64_t sink = checksum;
    const double durationMs = std::chrono::duration<double, std::milli>(overallEnd - overallStart).count();
    const double opsPerSec = static_cast<double>(numOps) / (durationMs / 1000.0);
    const double avgLatencyNs = (durationMs * 1000000.0) / static_cast<double>(numOps);

    std::cout << "====================================================\n";
    std::cout << "  " << title << "\n";
    std::cout << "  60% Add / 20% Cancel / 20% Modify | prefill=" << prefillOrders << " | levels=" << numLevels << "\n";
    std::cout << "====================================================\n";
    std::cout << "  Total Operations:       " << numOps << "\n";
    std::cout << "  Total Trades Executed:  " << totalTrades << "\n";
    std::cout << "  Resting Orders at End:  " << book.Size() << "\n";
    std::cout << "  Trade Checksum (sink):  " << sink << "\n";
    std::cout << "  Elapsed Time:           " << std::fixed << std::setprecision(3) << durationMs << " ms\n";
    std::cout << "  Throughput:             " << std::fixed << std::setprecision(0) << opsPerSec << " ops/sec\n";
    std::cout << "  Overall Mean Latency:   " << std::fixed << std::setprecision(1) << avgLatencyNs << " ns/op\n";
    PrintBatchLatencySummary(batchPerOpNs, kBatchSize);
    std::cout << "====================================================\n\n";

    return opsPerSec;
}

void RunDeepOperationBreakdown(size_t prefillOrders, size_t opCount) {
    Orderbook book;
    for (size_t i = 0; i < prefillOrders; ++i) {
        const Side side = (i % 2 == 0) ? Side::Buy : Side::Sell;
        const Price price = (side == Side::Buy)
                                ? static_cast<Price>(10000 - 1 - (i % 1000))
                                : static_cast<Price>(10000 + 1 + (i % 1000));
        book.AddOrder(std::make_shared<Order>(OrderType::GoodTillCancel, i + 1, side, price, 10));
    }

    std::vector<OrderPointer> extra;
    extra.reserve(opCount);
    for (size_t i = 0; i < opCount; ++i) {
        extra.push_back(std::make_shared<Order>(
            OrderType::GoodTillCancel, prefillOrders + 100000 + i, Side::Buy, static_cast<Price>(8000 + (i % 500)), 10));
    }

    size_t tradeCount = 0;
    uint64_t checksum = 0;

    const auto a0 = std::chrono::steady_clock::now();
    for (const auto& o : extra) {
        AccumulateTrades(book.AddOrder(o), tradeCount, checksum);
    }
    const auto a1 = std::chrono::steady_clock::now();

    const auto m0 = std::chrono::steady_clock::now();
    for (size_t i = 0; i < opCount; ++i) {
        AccumulateTrades(
            book.ModifyOrder(OrderModify{
                static_cast<OrderId>(1 + 2 * i), Side::Buy, static_cast<Price>(8500 + (i % 500)), 15}),
            tradeCount,
            checksum);
    }
    const auto m1 = std::chrono::steady_clock::now();

    const auto c0 = std::chrono::steady_clock::now();
    for (size_t i = 0; i < opCount; ++i) {
        book.CancelOrder(prefillOrders + 100000 + i);
    }
    const auto c1 = std::chrono::steady_clock::now();

    volatile uint64_t sink = checksum + tradeCount;
    const double addNs = std::chrono::duration<double, std::nano>(a1 - a0).count() / static_cast<double>(opCount);
    const double modNs = std::chrono::duration<double, std::nano>(m1 - m0).count() / static_cast<double>(opCount);
    const double canNs = std::chrono::duration<double, std::nano>(c1 - c0).count() / static_cast<double>(opCount);

    std::cout << "====================================================\n";
    std::cout << "  BENCHMARK D: PER-OP BREAKDOWN (" << prefillOrders << " RESTING ORDERS)\n";
    std::cout << "  " << opCount << " non-crossing ops each (pre-allocated Order ptrs)\n";
    std::cout << "====================================================\n";
    std::cout << std::fixed << std::setprecision(1)
              << "  AddOrder (non-cross):   " << addNs << " ns/op\n"
              << "  ModifyOrder (non-cross):" << modNs << " ns/op\n"
              << "  CancelOrder:            " << canNs << " ns/op\n"
              << "  Trades/Sink:            " << sink << "\n";
    std::cout << "====================================================\n\n";
}

} // namespace

int main(int argc, char* argv[]) {
    size_t mixedOps = 250000;
    if (argc > 1) {
        const long long parsed = std::atoll(argv[1]);
        if (parsed >= 1000) {
            mixedOps = static_cast<size_t>(parsed);
        }
    }

    std::cout << "[Benchmark] Orderbook Benchmark Suite\n";
    std::cout << "  Threads:                1 (background GFD prune thread idle)\n";
    std::cout << "  sizeof(Trade):          " << sizeof(Trade) << " bytes\n\n";

    const double hotOps = RunLegacyHotBurst(100000);
    const double deepPreallocOps = RunDeepMixedWorkload(
        mixedOps, 50000, 2000, false, "BENCHMARK B: DEEP-BOOK MIXED (PRE-ALLOCATED)");
    const double deepAllocOps = RunDeepMixedWorkload(
        mixedOps, 50000, 2000, true, "BENCHMARK C: DEEP-BOOK MIXED (WITH MAKE_SHARED)");
    RunDeepOperationBreakdown(100000, 10000);

    if (hotOps <= 10000.0 || deepPreallocOps <= 10000.0 || deepAllocOps <= 10000.0) {
        std::cerr << "[FAIL] Throughput below 10,000 ops/sec threshold.\n";
        return 1;
    }

    return 0;
}
