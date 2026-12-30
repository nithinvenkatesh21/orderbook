#include <atomic>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <thread>
#include <vector>

#include "orderbook/Orderbook.hpp"

using namespace orderbook;

namespace {

void RequireImpl(bool condition, const char* expr, int line) {
    if (!condition) {
        std::cerr << "[FAIL] Line " << line << ": " << expr << "\n";
        std::exit(1);
    }
}

#define REQUIRE(cond) RequireImpl((cond), #cond, __LINE__)

Quantity TotalVolume(const LevelInfos& levels) {
    Quantity total = 0;
    for (const auto& level : levels) {
        total += level.quantity;
    }
    return total;
}

} // namespace

void TestSimpleLimitMatch() {
    std::cout << "  - Running TestSimpleLimitMatch...\n";
    Orderbook book;

    auto sellOrder = std::make_shared<Order>(OrderType::GoodTillCancel, 1, Side::Sell, 100, 10);
    auto trades1 = book.AddOrder(sellOrder);
    REQUIRE(trades1.empty());
    REQUIRE(book.Size() == 1);

    auto buyOrder = std::make_shared<Order>(OrderType::GoodTillCancel, 2, Side::Buy, 100, 10);
    auto trades2 = book.AddOrder(buyOrder);
    REQUIRE(trades2.size() == 1);
    REQUIRE(book.Size() == 0);

    const auto& trade = trades2.front();
    REQUIRE(trade.GetBidTrade().orderId == 2);
    REQUIRE(trade.GetAskTrade().orderId == 1);
    REQUIRE(trade.GetBidTrade().quantity == 10);
    REQUIRE(trade.GetBidTrade().price == 100);
    REQUIRE(trade.GetAskTrade().price == 100);
}

void TestPartialFillAndCancel() {
    std::cout << "  - Running TestPartialFillAndCancel...\n";
    Orderbook book;

    auto sellOrder = std::make_shared<Order>(OrderType::GoodTillCancel, 10, Side::Sell, 200, 50);
    book.AddOrder(sellOrder);

    auto buyOrder = std::make_shared<Order>(OrderType::GoodTillCancel, 11, Side::Buy, 200, 20);
    auto trades = book.AddOrder(buyOrder);
    REQUIRE(trades.size() == 1);
    REQUIRE(sellOrder->GetRemainingQuantity() == 30);
    REQUIRE(book.Size() == 1);

    book.CancelOrder(10);
    REQUIRE(book.Size() == 0);
}

void TestOrderModify() {
    std::cout << "  - Running TestOrderModify...\n";
    Orderbook book;

    auto buyOrder = std::make_shared<Order>(OrderType::GoodTillCancel, 100, Side::Buy, 50, 100);
    book.AddOrder(buyOrder);
    REQUIRE(book.Size() == 1);

    OrderModify modifyReq(100, Side::Buy, 55, 150);
    auto trades = book.ModifyOrder(modifyReq);
    REQUIRE(trades.empty());
    REQUIRE(book.Size() == 1);

    auto infos = book.GetOrderInfos();
    REQUIRE(infos.GetBids().size() == 1);
    REQUIRE(infos.GetBids().front().price == 55);
    REQUIRE(infos.GetBids().front().quantity == 150);

    // Modifying to cross opposite side matches immediately
    book.AddOrder(std::make_shared<Order>(OrderType::GoodTillCancel, 101, Side::Sell, 60, 100));
    auto crossTrades = book.ModifyOrder(OrderModify{100, Side::Buy, 60, 100});
    REQUIRE(crossTrades.size() == 1);
    REQUIRE(crossTrades.front().GetBidTrade().orderId == 100);
    REQUIRE(crossTrades.front().GetAskTrade().orderId == 101);
    REQUIRE(crossTrades.front().GetBidTrade().quantity == 100);
    REQUIRE(book.Size() == 0);
}

void TestDuplicateIdAndMissingOperations() {
    std::cout << "  - Running TestDuplicateIdAndMissingOperations...\n";
    Orderbook book;

    auto order1 = std::make_shared<Order>(OrderType::GoodTillCancel, 1, Side::Buy, 100, 10);
    auto duplicate = std::make_shared<Order>(OrderType::GoodTillCancel, 1, Side::Sell, 90, 10);
    REQUIRE(book.AddOrder(order1).empty());
    REQUIRE(book.AddOrder(duplicate).empty());
    REQUIRE(book.Size() == 1);

    // Cancelling/modifying missing IDs are safe no-ops
    book.CancelOrder(999);
    REQUIRE(book.ModifyOrder(OrderModify{999, Side::Buy, 100, 10}).empty());
    REQUIRE(book.Size() == 1);
}

void TestFifoPriceTimePriority() {
    std::cout << "  - Running TestFifoPriceTimePriority...\n";
    Orderbook book;

    book.AddOrder(std::make_shared<Order>(OrderType::GoodTillCancel, 1, Side::Sell, 101, 20));
    book.AddOrder(std::make_shared<Order>(OrderType::GoodTillCancel, 2, Side::Sell, 100, 10));
    book.AddOrder(std::make_shared<Order>(OrderType::GoodTillCancel, 3, Side::Sell, 100, 15));

    auto trades = book.AddOrder(std::make_shared<Order>(OrderType::GoodTillCancel, 4, Side::Buy, 101, 30));
    REQUIRE(trades.size() == 3);
    REQUIRE(trades[0].GetAskTrade().orderId == 2 && trades[0].GetAskTrade().quantity == 10);
    REQUIRE(trades[1].GetAskTrade().orderId == 3 && trades[1].GetAskTrade().quantity == 15);
    REQUIRE(trades[2].GetAskTrade().orderId == 1 && trades[2].GetAskTrade().quantity == 5);
    REQUIRE(book.Size() == 1);
}

void TestMarketOrders() {
    std::cout << "  - Running TestMarketOrders...\n";
    Orderbook book;

    // Market order on empty opposite side is rejected
    auto emptyMarket = std::make_shared<Order>(1, Side::Buy, 50);
    REQUIRE(book.AddOrder(emptyMarket).empty());
    REQUIRE(book.Size() == 0);

    // Market buy sweeps multiple ask levels; excess rests as GTC at worst ask (105)
    book.AddOrder(std::make_shared<Order>(OrderType::GoodTillCancel, 2, Side::Sell, 100, 20));
    book.AddOrder(std::make_shared<Order>(OrderType::GoodTillCancel, 3, Side::Sell, 105, 30));

    auto marketBuy = std::make_shared<Order>(4, Side::Buy, 70);
    auto buyTrades = book.AddOrder(marketBuy);
    REQUIRE(buyTrades.size() == 2);
    REQUIRE(buyTrades[0].GetAskTrade().orderId == 2 && buyTrades[0].GetAskTrade().quantity == 20);
    REQUIRE(buyTrades[1].GetAskTrade().orderId == 3 && buyTrades[1].GetAskTrade().quantity == 30);
    REQUIRE(marketBuy->GetOrderType() == OrderType::GoodTillCancel);
    REQUIRE(marketBuy->GetPrice() == 105);
    REQUIRE(marketBuy->GetRemainingQuantity() == 20);
    REQUIRE(book.Size() == 1);

    auto infosAfterBuy = book.GetOrderInfos();
    REQUIRE(infosAfterBuy.GetAsks().empty());
    REQUIRE(infosAfterBuy.GetBids().size() == 1);
    REQUIRE(infosAfterBuy.GetBids().front().price == 105);
    REQUIRE(infosAfterBuy.GetBids().front().quantity == 20);

    // Market sell sweeps bids; excess rests as GTC at worst bid (105)
    auto marketSell = std::make_shared<Order>(5, Side::Sell, 35);
    auto sellTrades = book.AddOrder(marketSell);
    REQUIRE(sellTrades.size() == 1);
    REQUIRE(sellTrades[0].GetBidTrade().orderId == 4 && sellTrades[0].GetBidTrade().quantity == 20);
    REQUIRE(marketSell->GetOrderType() == OrderType::GoodTillCancel);
    REQUIRE(marketSell->GetPrice() == 105);
    REQUIRE(marketSell->GetRemainingQuantity() == 15);
    REQUIRE(book.Size() == 1);
}

void TestFillAndKill() {
    std::cout << "  - Running TestFillAndKill...\n";
    Orderbook book;

    // Cannot match on empty book or non-crossing price
    REQUIRE(book.AddOrder(std::make_shared<Order>(OrderType::FillAndKill, 1, Side::Buy, 100, 10)).empty());
    REQUIRE(book.Size() == 0);

    book.AddOrder(std::make_shared<Order>(OrderType::GoodTillCancel, 2, Side::Sell, 105, 40));
    REQUIRE(book.AddOrder(std::make_shared<Order>(OrderType::FillAndKill, 3, Side::Buy, 104, 10)).empty());
    REQUIRE(book.Size() == 1);

    // Partial fill at cross-price (110 vs 105): must NOT deadlock and must cancel remainder
    auto fakBuy = std::make_shared<Order>(OrderType::FillAndKill, 4, Side::Buy, 110, 100);
    auto trades1 = book.AddOrder(fakBuy);
    REQUIRE(trades1.size() == 1);
    REQUIRE(trades1[0].GetBidTrade().quantity == 40);
    REQUIRE(book.Size() == 0);
    REQUIRE(book.GetOrderInfos().GetBids().empty());
    REQUIRE(book.GetOrderInfos().GetAsks().empty());

    // Partial fill at exact SAME price (100 vs 100): verifies no deadlock and no level-data corruption
    book.AddOrder(std::make_shared<Order>(OrderType::GoodTillCancel, 5, Side::Sell, 100, 40));
    auto fakBuySame = std::make_shared<Order>(OrderType::FillAndKill, 6, Side::Buy, 100, 100);
    auto trades2 = book.AddOrder(fakBuySame);
    REQUIRE(trades2.size() == 1);
    REQUIRE(trades2[0].GetBidTrade().quantity == 40);
    REQUIRE(book.Size() == 0);

    // Verify ask-side FAK partial fill cancels remainder without deadlocking
    book.AddOrder(std::make_shared<Order>(OrderType::GoodTillCancel, 7, Side::Buy, 100, 25));
    auto fakSell = std::make_shared<Order>(OrderType::FillAndKill, 8, Side::Sell, 100, 60);
    auto trades3 = book.AddOrder(fakSell);
    REQUIRE(trades3.size() == 1);
    REQUIRE(trades3[0].GetAskTrade().quantity == 25);
    REQUIRE(book.Size() == 0);

    // Confirm data_ remains clean after same-price FAK cancellation
    book.AddOrder(std::make_shared<Order>(OrderType::GoodTillCancel, 9, Side::Sell, 100, 50));
    auto fokVerify = std::make_shared<Order>(OrderType::FillOrKill, 10, Side::Buy, 100, 50);
    REQUIRE(book.AddOrder(fokVerify).size() == 1);
    REQUIRE(book.Size() == 0);
}

void TestFillOrKill() {
    std::cout << "  - Running TestFillOrKill...\n";
    Orderbook book;

    // Empty opposite side -> rejected
    REQUIRE(book.AddOrder(std::make_shared<Order>(OrderType::FillOrKill, 1, Side::Buy, 105, 50)).empty());
    REQUIRE(book.Size() == 0);

    // Multi-level depth: 30 @ 100, 40 @ 102, 50 @ 105
    book.AddOrder(std::make_shared<Order>(OrderType::GoodTillCancel, 2, Side::Sell, 100, 30));
    book.AddOrder(std::make_shared<Order>(OrderType::GoodTillCancel, 3, Side::Sell, 102, 40));
    book.AddOrder(std::make_shared<Order>(OrderType::GoodTillCancel, 4, Side::Sell, 105, 50));

    // Request 71 @ limit 102 (only 70 available within limit) -> rejected with zero fills
    REQUIRE(book.AddOrder(std::make_shared<Order>(OrderType::FillOrKill, 5, Side::Buy, 102, 71)).empty());
    REQUIRE(book.Size() == 3);
    REQUIRE(TotalVolume(book.GetOrderInfos().GetAsks()) == 120);

    // Request 70 @ limit 102 -> fully filled across 100 and 102; 105 untouched
    auto trades = book.AddOrder(std::make_shared<Order>(OrderType::FillOrKill, 6, Side::Buy, 102, 70));
    REQUIRE(trades.size() == 2);
    REQUIRE(trades[0].GetAskTrade().price == 100 && trades[0].GetAskTrade().quantity == 30);
    REQUIRE(trades[1].GetAskTrade().price == 102 && trades[1].GetAskTrade().quantity == 40);
    REQUIRE(book.Size() == 1);
    REQUIRE(book.GetOrderInfos().GetAsks().front().price == 105);
    REQUIRE(book.GetOrderInfos().GetAsks().front().quantity == 50);

    // Same-price partial fill regression test for LevelData integrity:
    // GTC Buy 100 @ 105 vs resting Ask 50 @ 105 leaves 50 bid resting at 105.
    auto restTrades = book.AddOrder(std::make_shared<Order>(OrderType::GoodTillCancel, 7, Side::Buy, 105, 100));
    REQUIRE(restTrades.size() == 1);
    REQUIRE(book.Size() == 1);

    // FOK Sell 50 @ 105 MUST succeed (previously failed because asks_.empty() erased data_[105])
    auto fokSell = std::make_shared<Order>(OrderType::FillOrKill, 8, Side::Sell, 105, 50);
    auto fokSellTrades = book.AddOrder(fokSell);
    REQUIRE(fokSellTrades.size() == 1);
    REQUIRE(fokSellTrades[0].GetBidTrade().quantity == 50);
    REQUIRE(book.Size() == 0);
}

void TestGoodForDayPruningAndShutdown() {
    std::cout << "  - Running TestGoodForDayPruningAndShutdown...\n";

    std::atomic<int> callCount{0};
    {
        Orderbook book([&callCount]() -> std::chrono::system_clock::duration {
            if (callCount.fetch_add(1) == 0) {
                return std::chrono::milliseconds(50);
            }
            return std::chrono::hours(1);
        });

        book.AddOrder(std::make_shared<Order>(OrderType::GoodForDay, 1, Side::Buy, 100, 10));
        book.AddOrder(std::make_shared<Order>(OrderType::GoodForDay, 2, Side::Sell, 105, 20));
        book.AddOrder(std::make_shared<Order>(OrderType::GoodTillCancel, 3, Side::Buy, 99, 30));
        REQUIRE(book.Size() == 3);

        // Wait up to 2 seconds for background pruning thread to remove GFD orders only
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (book.Size() != 1 && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }

        REQUIRE(book.Size() == 1);
        auto infos = book.GetOrderInfos();
        REQUIRE(infos.GetBids().size() == 1);
        REQUIRE(infos.GetBids().front().price == 99);
        REQUIRE(infos.GetBids().front().quantity == 30);
        REQUIRE(infos.GetAsks().empty());
    }

    // Rapid construct/destroy checks destructor shutdown does not suffer lost-wakeup hangs
    const auto start = std::chrono::steady_clock::now();
    for (int i = 0; i < 50; ++i) {
        Orderbook book([] { return std::chrono::hours(1); });
        book.AddOrder(std::make_shared<Order>(OrderType::GoodForDay, static_cast<OrderId>(i + 1), Side::Buy, 100, 1));
    }
    const auto elapsed = std::chrono::steady_clock::now() - start;
    REQUIRE(elapsed < std::chrono::seconds(5));
}

void TestConcurrentModifyVsCancelAtomicity() {
    std::cout << "  - Running TestConcurrentModifyVsCancelAtomicity...\n";
    Orderbook book;

    // If ModifyOrder is non-atomic, CancelOrder can interleave between Cancel and Add,
    // resurrecting the cancelled order and leaving book.Size() == 1.
    for (OrderId id = 1; id <= 500; ++id) {
        book.AddOrder(std::make_shared<Order>(OrderType::GoodTillCancel, id, Side::Buy, 100, 10));

        std::atomic<bool> start{false};
        std::thread modifier([&] {
            while (!start.load(std::memory_order_acquire)) { }
            book.ModifyOrder(OrderModify{id, Side::Buy, 101, 20});
        });
        std::thread canceller([&] {
            while (!start.load(std::memory_order_acquire)) { }
            book.CancelOrder(id);
        });

        start.store(true, std::memory_order_release);
        modifier.join();
        canceller.join();

        REQUIRE(book.Size() == 0);
    }
}

void TestConcurrentMixedWorkload() {
    std::cout << "  - Running TestConcurrentMixedWorkload...\n";
    Orderbook book;

    constexpr int kNumThreads = 4;
    constexpr int kOpsPerThread = 2000;
    std::atomic<OrderId> nextId{1};
    std::vector<std::thread> workers;
    workers.reserve(kNumThreads);

    for (int t = 0; t < kNumThreads; ++t) {
        workers.emplace_back([&, t] {
            for (int i = 0; i < kOpsPerThread; ++i) {
                const OrderId id = nextId.fetch_add(1, std::memory_order_relaxed);
                const Side side = ((i + t) % 2 == 0) ? Side::Buy : Side::Sell;
                const Price price = 100 + static_cast<Price>((i + t * 3) % 10);
                const Quantity qty = 5 + static_cast<Quantity>(i % 20);

                switch (i % 7) {
                    case 0:
                    case 1:
                        book.AddOrder(std::make_shared<Order>(OrderType::GoodTillCancel, id, side, price, qty));
                        break;
                    case 2:
                        book.AddOrder(std::make_shared<Order>(OrderType::FillAndKill, id, side, price, qty));
                        break;
                    case 3:
                        book.AddOrder(std::make_shared<Order>(OrderType::FillOrKill, id, side, price, qty));
                        break;
                    case 4:
                        book.AddOrder(std::make_shared<Order>(id, side, qty));
                        break;
                    case 5:
                        if (id > 5) {
                            book.ModifyOrder(OrderModify{id - 5, side, price, qty});
                        }
                        break;
                    case 6:
                        if (id > 3) {
                            book.CancelOrder(id - 3);
                        }
                        break;
                }

                if (i % 100 == 0) {
                    [[maybe_unused]] const auto snapshot = book.GetOrderInfos();
                    [[maybe_unused]] const auto sz = book.Size();
                }
            }
        });
    }

    for (auto& w : workers) {
        w.join();
    }

    // Post-quiescence sanity: snapshot bid/ask book must remain uncrossed with no zero-volume levels
    const auto infos = book.GetOrderInfos();
    if (!infos.GetBids().empty() && !infos.GetAsks().empty()) {
        REQUIRE(infos.GetBids().front().price < infos.GetAsks().front().price);
    }
    for (const auto& lvl : infos.GetBids()) {
        REQUIRE(lvl.quantity > 0);
    }
    for (const auto& lvl : infos.GetAsks()) {
        REQUIRE(lvl.quantity > 0);
    }
}

void TestInputValidationAndLevelInfos() {
    std::cout << "  - Running TestInputValidationAndLevelInfos...\n";
    Orderbook book;

    // Null order, zero-quantity order, and InvalidPrice limit order are rejected
    REQUIRE(book.AddOrder(nullptr).empty());
    REQUIRE(book.AddOrder(std::make_shared<Order>(OrderType::GoodTillCancel, 1, Side::Buy, 100, 0)).empty());
    REQUIRE(book.AddOrder(std::make_shared<Order>(OrderType::GoodTillCancel, 2, Side::Buy, Constants::InvalidPrice, 10)).empty());
    REQUIRE(book.Size() == 0);

    // Multi-level sorting and data_-backed volume aggregation
    book.AddOrder(std::make_shared<Order>(OrderType::GoodTillCancel, 10, Side::Buy, 98, 15));
    book.AddOrder(std::make_shared<Order>(OrderType::GoodTillCancel, 11, Side::Buy, 100, 20));
    book.AddOrder(std::make_shared<Order>(OrderType::GoodTillCancel, 12, Side::Buy, 100, 30));
    book.AddOrder(std::make_shared<Order>(OrderType::GoodTillCancel, 13, Side::Sell, 105, 25));
    book.AddOrder(std::make_shared<Order>(OrderType::GoodTillCancel, 14, Side::Sell, 103, 10));
    book.AddOrder(std::make_shared<Order>(OrderType::GoodTillCancel, 15, Side::Sell, 103, 40));

    // Invalid modifies must NOT cancel the existing resting order
    REQUIRE(book.ModifyOrder(OrderModify{11, Side::Buy, 100, 0}).empty());
    REQUIRE(book.ModifyOrder(OrderModify{11, Side::Buy, Constants::InvalidPrice, 50}).empty());
    REQUIRE(book.Size() == 6);

    // Partial match at 100 (bid) and 103 (ask) + cancel
    book.AddOrder(std::make_shared<Order>(OrderType::GoodTillCancel, 16, Side::Sell, 100, 12));
    book.CancelOrder(14);

    const auto infos = book.GetOrderInfos();
    REQUIRE(infos.GetBids().size() == 2);
    REQUIRE(infos.GetBids()[0].price == 100 && infos.GetBids()[0].quantity == 38);
    REQUIRE(infos.GetBids()[1].price == 98 && infos.GetBids()[1].quantity == 15);
    REQUIRE(infos.GetAsks().size() == 2);
    REQUIRE(infos.GetAsks()[0].price == 103 && infos.GetAsks()[0].quantity == 40);
    REQUIRE(infos.GetAsks()[1].price == 105 && infos.GetAsks()[1].quantity == 25);

    // Multi-level FOK Sell check (sorted bids Walk): 38 @ 100 + 15 @ 98 = 53
    REQUIRE(book.AddOrder(std::make_shared<Order>(OrderType::FillOrKill, 17, Side::Sell, 98, 54)).empty());
    REQUIRE(book.Size() == 5);
    auto fokSell = book.AddOrder(std::make_shared<Order>(OrderType::FillOrKill, 18, Side::Sell, 98, 53));
    REQUIRE(fokSell.size() == 3);
    REQUIRE(book.GetOrderInfos().GetBids().empty());
}

void TestConcurrentSnapshotConsistency() {
    std::cout << "  - Running TestConcurrentSnapshotConsistency...\n";
    Orderbook book;
    std::atomic<bool> done{false};

    std::thread writer([&] {
        for (OrderId i = 1; i <= 4000; ++i) {
            const Side side = (i % 2 == 0) ? Side::Buy : Side::Sell;
            const Price price = 100 + static_cast<Price>(i % 12);
            book.AddOrder(std::make_shared<Order>(OrderType::GoodTillCancel, i, side, price, 10));
            if (i % 5 == 0 && i > 20) {
                book.CancelOrder(i - 20);
            }
            if (i % 7 == 0 && i > 10) {
                book.ModifyOrder(OrderModify{i - 10, side, price + 1, 15});
            }
        }
        done.store(true, std::memory_order_release);
    });

    std::thread reader([&] {
        while (!done.load(std::memory_order_acquire)) {
            const auto infos = book.GetOrderInfos();
            const auto& bids = infos.GetBids();
            const auto& asks = infos.GetAsks();
            if (!bids.empty() && !asks.empty()) {
                REQUIRE(bids.front().price < asks.front().price);
            }
            for (std::size_t i = 1; i < bids.size(); ++i) {
                REQUIRE(bids[i - 1].price > bids[i].price);
                REQUIRE(bids[i].quantity > 0);
            }
            for (std::size_t i = 1; i < asks.size(); ++i) {
                REQUIRE(asks[i - 1].price < asks[i].price);
                REQUIRE(asks[i].quantity > 0);
            }
        }
    });

    writer.join();
    reader.join();
}

int main() {
    std::cout << "[Test] Running Orderbook Matching Engine tests...\n";

    TestSimpleLimitMatch();
    TestPartialFillAndCancel();
    TestOrderModify();
    TestDuplicateIdAndMissingOperations();
    TestFifoPriceTimePriority();
    TestMarketOrders();
    TestFillAndKill();
    TestFillOrKill();
    TestGoodForDayPruningAndShutdown();
    TestInputValidationAndLevelInfos();
    TestConcurrentModifyVsCancelAtomicity();
    TestConcurrentMixedWorkload();
    TestConcurrentSnapshotConsistency();

    std::cout << "[Test] All Orderbook Matching Engine tests passed!\n";
    return 0;
}
