#include <cstdlib>
#include <iostream>
#include <limits>

#include "orderbook/Constants.hpp"
#include "orderbook/LevelInfo.hpp"
#include "orderbook/OrderType.hpp"
#include "orderbook/Side.hpp"
#include "orderbook/TradeInfo.hpp"
#include "orderbook/Usings.hpp"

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

int main() {
    std::cout << "[Test] Verifying core types and constants...\n";

    REQUIRE(Constants::InvalidPrice == std::numeric_limits<Price>::min());

    const TradeInfo tradeInfo{101, 1500, 50};
    REQUIRE(tradeInfo.orderId == 101);
    REQUIRE(tradeInfo.price == 1500);
    REQUIRE(tradeInfo.quantity == 50);

    const LevelInfo levelInfo{1500, 200};
    REQUIRE(levelInfo.price == 1500);
    REQUIRE(levelInfo.quantity == 200);

    REQUIRE(Side::Buy != Side::Sell);
    REQUIRE(OrderType::GoodTillCancel != OrderType::Market);

    std::cout << "[Test] All core type checks passed successfully!\n";
    return 0;
}
