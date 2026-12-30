#include <cstdlib>
#include <iostream>
#include <stdexcept>

#include "orderbook/Order.hpp"
#include "orderbook/OrderModify.hpp"
#include "orderbook/OrderbookLevelInfos.hpp"
#include "orderbook/Trade.hpp"

using namespace orderbook;

namespace {

void RequireImpl(bool condition, const char* expr, int line) {
    if (!condition) {
        std::cerr << "[FAIL] Line " << line << ": " << expr << "\n";
        std::exit(1);
    }
}

#define REQUIRE(cond) RequireImpl((cond), #cond, __LINE__)

} // namespace

void TestOrderCreationAndGetters() {
    Order order(OrderType::GoodTillCancel, 1001, Side::Buy, 150, 10);
    REQUIRE(order.GetOrderId() == 1001);
    REQUIRE(order.GetSide() == Side::Buy);
    REQUIRE(order.GetPrice() == 150);
    REQUIRE(order.GetOrderType() == OrderType::GoodTillCancel);
    REQUIRE(order.GetInitialQuantity() == 10);
    REQUIRE(order.GetRemainingQuantity() == 10);
    REQUIRE(order.GetFilledQuantity() == 0);
    REQUIRE(!order.IsFilled());
}

void TestOrderFills() {
    Order order(OrderType::GoodTillCancel, 1002, Side::Sell, 200, 50);

    order.Fill(20);
    REQUIRE(order.GetRemainingQuantity() == 30);
    REQUIRE(order.GetFilledQuantity() == 20);
    REQUIRE(!order.IsFilled());

    order.Fill(30);
    REQUIRE(order.GetRemainingQuantity() == 0);
    REQUIRE(order.GetFilledQuantity() == 50);
    REQUIRE(order.IsFilled());

    bool threw = false;
    try {
        order.Fill(1);
    } catch (const std::logic_error& ex) {
        threw = true;
        std::cout << "  [Expected Exception] " << ex.what() << "\n";
    }
    REQUIRE(threw);
}

void TestMarketOrderConversion() {
    Order marketOrder(1003, Side::Buy, 25);
    REQUIRE(marketOrder.GetOrderType() == OrderType::Market);
    REQUIRE(marketOrder.GetPrice() == Constants::InvalidPrice);

    marketOrder.ToGoodTillCancel(175);
    REQUIRE(marketOrder.GetOrderType() == OrderType::GoodTillCancel);
    REQUIRE(marketOrder.GetPrice() == 175);

    bool threw = false;
    try {
        marketOrder.ToGoodTillCancel(180);
    } catch (const std::logic_error& ex) {
        threw = true;
        std::cout << "  [Expected Exception] " << ex.what() << "\n";
    }
    REQUIRE(threw);
}

void TestOrderModifyAndTrade() {
    OrderModify modify(2001, Side::Sell, 300, 100);
    REQUIRE(modify.GetOrderId() == 2001);
    REQUIRE(modify.GetSide() == Side::Sell);
    REQUIRE(modify.GetPrice() == 300);
    REQUIRE(modify.GetQuantity() == 100);

    auto convertedPtr = modify.ToOrderPointer(OrderType::GoodTillCancel);
    REQUIRE(convertedPtr->GetOrderId() == 2001);
    REQUIRE(convertedPtr->GetOrderType() == OrderType::GoodTillCancel);

    TradeInfo bidTrade{1, 100, 10};
    TradeInfo askTrade{2, 100, 10};
    Trade trade(bidTrade, askTrade);
    REQUIRE(trade.GetBidTrade().orderId == 1);
    REQUIRE(trade.GetAskTrade().orderId == 2);
}

int main() {
    std::cout << "[Test] Running domain entity tests...\n";

    TestOrderCreationAndGetters();
    TestOrderFills();
    TestMarketOrderConversion();
    TestOrderModifyAndTrade();

    std::cout << "[Test] All domain entity tests passed!\n";
    return 0;
}
