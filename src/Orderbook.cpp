#include "orderbook/Orderbook.hpp"

#include <algorithm>
#include <chrono>
#include <ctime>
#include <utility>

namespace orderbook {

namespace {

// Portable thread-safe localtime helper
std::tm GetLocalTime(std::time_t timer) {
    std::tm result{};
#if defined(_WIN32)
    localtime_s(&result, &timer);
#else
    localtime_r(&timer, &result);
#endif
    return result;
}

std::chrono::system_clock::duration DefaultNextPruneDelay() {
    using namespace std::chrono;
    const auto end = hours(16);

    const auto now = system_clock::now();
    const auto now_c = system_clock::to_time_t(now);
    std::tm now_parts = GetLocalTime(now_c);

    if (now_parts.tm_hour >= end.count()) {
        now_parts.tm_mday += 1;
    }

    now_parts.tm_hour = static_cast<int>(end.count());
    now_parts.tm_min = 0;
    now_parts.tm_sec = 0;

    const auto next = system_clock::from_time_t(std::mktime(&now_parts));
    return next - now + milliseconds(100);
}

} // namespace

void Orderbook::PruneGoodForDayOrders() {
    while (true) {
        const auto till = nextPruneDelay_ ? nextPruneDelay_() : DefaultNextPruneDelay();

        {
            std::unique_lock ordersLock{ordersMutex_};

            const bool shouldStop = shutdownConditionVariable_.wait_for(
                ordersLock,
                till,
                [this] { return shutdown_.load(std::memory_order_acquire); }
            );
            if (shouldStop) {
                return;
            }

            OrderIds orderIds;
            for (const auto& [orderId, entry] : orders_) {
                if (entry.order_->GetOrderType() == OrderType::GoodForDay) {
                    orderIds.push_back(orderId);
                }
            }

            for (const auto& orderId : orderIds) {
                CancelOrderInternal(orderId);
            }
        }
    }
}

void Orderbook::CancelOrderInternal(OrderId orderId) {
    auto it = orders_.find(orderId);
    if (it == orders_.end()) {
        return;
    }

    const auto order = it->second.order_;
    const auto iterator = it->second.location_;
    orders_.erase(it);

    const Price price = order->GetPrice();
    if (order->GetSide() == Side::Sell) {
        auto levelIt = asks_.find(price);
        levelIt->second.erase(iterator);
        if (levelIt->second.empty()) {
            asks_.erase(levelIt);
        }
    } else {
        auto levelIt = bids_.find(price);
        levelIt->second.erase(iterator);
        if (levelIt->second.empty()) {
            bids_.erase(levelIt);
        }
    }

    OnOrderCancelled(order);
}

void Orderbook::OnOrderCancelled(OrderPointer order) {
    UpdateLevelData(order->GetPrice(), order->GetRemainingQuantity(), LevelData::Action::Remove);
}

void Orderbook::OnOrderAdded(OrderPointer order) {
    UpdateLevelData(order->GetPrice(), order->GetRemainingQuantity(), LevelData::Action::Add);
}

void Orderbook::OnOrderMatched(Price price, Quantity quantity, bool isFullyFilled) {
    UpdateLevelData(price, quantity, isFullyFilled ? LevelData::Action::Remove : LevelData::Action::Match);
}

void Orderbook::UpdateLevelData(Price price, Quantity quantity, LevelData::Action action) {
    auto& data = data_[price];

    if (action == LevelData::Action::Add) {
        ++data.count_;
        data.quantity_ += quantity;
    } else if (action == LevelData::Action::Remove) {
        --data.count_;
        data.quantity_ -= quantity;
    } else {
        data.quantity_ -= quantity;
    }

    if (data.count_ == 0) {
        data_.erase(price);
    }
}

bool Orderbook::CanFullyFill(Side side, Price price, Quantity quantity) const {
    if (!CanMatch(side, price)) {
        return false;
    }

    if (side == Side::Buy) {
        for (const auto& [levelPrice, _] : asks_) {
            if (levelPrice > price) {
                break;
            }
            const Quantity levelQty = data_.at(levelPrice).quantity_;
            if (quantity <= levelQty) {
                return true;
            }
            quantity -= levelQty;
        }
    } else {
        for (const auto& [levelPrice, _] : bids_) {
            if (levelPrice < price) {
                break;
            }
            const Quantity levelQty = data_.at(levelPrice).quantity_;
            if (quantity <= levelQty) {
                return true;
            }
            quantity -= levelQty;
        }
    }

    return false;
}

bool Orderbook::CanMatch(Side side, Price price) const {
    if (side == Side::Buy) {
        if (asks_.empty()) {
            return false;
        }
        const auto& [bestAsk, _] = *asks_.begin();
        return price >= bestAsk;
    } else {
        if (bids_.empty()) {
            return false;
        }
        const auto& [bestBid, _] = *bids_.begin();
        return price <= bestBid;
    }
}

Trades Orderbook::MatchOrders() {
    if (bids_.empty() || asks_.empty()) {
        return {};
    }

    if (bids_.begin()->first < asks_.begin()->first) {
        return {};
    }

    Trades trades;

    while (true) {
        if (bids_.empty() || asks_.empty()) {
            break;
        }

        auto bidLevelIt = bids_.begin();
        auto askLevelIt = asks_.begin();
        const Price bidPrice = bidLevelIt->first;
        const Price askPrice = askLevelIt->first;

        if (bidPrice < askPrice) {
            break;
        }

        auto& bids = bidLevelIt->second;
        auto& asks = askLevelIt->second;

        while (!bids.empty() && !asks.empty()) {
            auto bid = bids.front();
            auto ask = asks.front();

            Quantity quantity = std::min(bid->GetRemainingQuantity(), ask->GetRemainingQuantity());

            bid->Fill(quantity);
            ask->Fill(quantity);

            if (bid->IsFilled()) {
                bids.pop_front();
                orders_.erase(bid->GetOrderId());
            }

            if (ask->IsFilled()) {
                asks.pop_front();
                orders_.erase(ask->GetOrderId());
            }

            trades.push_back(Trade{
                TradeInfo{bid->GetOrderId(), bid->GetPrice(), quantity},
                TradeInfo{ask->GetOrderId(), ask->GetPrice(), quantity}
            });

            OnOrderMatched(bid->GetPrice(), quantity, bid->IsFilled());
            OnOrderMatched(ask->GetPrice(), quantity, ask->IsFilled());
        }

        if (bids.empty()) {
            bids_.erase(bidLevelIt);
        }

        if (asks.empty()) {
            asks_.erase(askLevelIt);
        }
    }

    if (!bids_.empty()) {
        auto& [_, bids] = *bids_.begin();
        auto& order = bids.front();
        if (order->GetOrderType() == OrderType::FillAndKill) {
            CancelOrderInternal(order->GetOrderId());
        }
    }

    if (!asks_.empty()) {
        auto& [_, asks] = *asks_.begin();
        auto& order = asks.front();
        if (order->GetOrderType() == OrderType::FillAndKill) {
            CancelOrderInternal(order->GetOrderId());
        }
    }

    return trades;
}

Orderbook::Orderbook()
    : Orderbook(DefaultNextPruneDelay) { }

Orderbook::Orderbook(std::function<std::chrono::system_clock::duration()> nextPruneDelay)
    : nextPruneDelay_{std::move(nextPruneDelay)}
    , ordersPruneThread_{[this] { PruneGoodForDayOrders(); }} { }

Orderbook::~Orderbook() {
    {
        std::scoped_lock ordersLock{ordersMutex_};
        shutdown_.store(true, std::memory_order_release);
    }
    shutdownConditionVariable_.notify_one();
    if (ordersPruneThread_.joinable()) {
        ordersPruneThread_.join();
    }
}

Trades Orderbook::AddOrder(OrderPointer order) {
    std::scoped_lock ordersLock{ordersMutex_};
    return AddOrderInternal(std::move(order));
}

Trades Orderbook::AddOrderInternal(OrderPointer order) {
    if (!order || order->GetRemainingQuantity() == 0) {
        return {};
    }

    if (orders_.contains(order->GetOrderId())) {
        return {};
    }

    if (order->GetOrderType() == OrderType::Market) {
        if (order->GetSide() == Side::Buy && !asks_.empty()) {
            const auto& [worstAsk, _] = *asks_.rbegin();
            order->ToGoodTillCancel(worstAsk);
        } else if (order->GetSide() == Side::Sell && !bids_.empty()) {
            const auto& [worstBid, _] = *bids_.rbegin();
            order->ToGoodTillCancel(worstBid);
        } else {
            return {};
        }
    } else if (order->GetPrice() == Constants::InvalidPrice) {
        return {};
    }

    if (order->GetOrderType() == OrderType::FillAndKill && !CanMatch(order->GetSide(), order->GetPrice())) {
        return {};
    }

    if (order->GetOrderType() == OrderType::FillOrKill && !CanFullyFill(order->GetSide(), order->GetPrice(), order->GetRemainingQuantity())) {
        return {};
    }

    OrderPointers::iterator iterator;

    if (order->GetSide() == Side::Buy) {
        auto& orders = bids_[order->GetPrice()];
        orders.push_back(order);
        iterator = std::prev(orders.end());
    } else {
        auto& orders = asks_[order->GetPrice()];
        orders.push_back(order);
        iterator = std::prev(orders.end());
    }

    orders_.insert({order->GetOrderId(), OrderEntry{order, iterator}});

    OnOrderAdded(order);

    return MatchOrders();
}

void Orderbook::CancelOrder(OrderId orderId) {
    std::scoped_lock ordersLock{ordersMutex_};
    CancelOrderInternal(orderId);
}

Trades Orderbook::ModifyOrder(OrderModify order) {
    if (order.GetQuantity() == 0 || order.GetPrice() == Constants::InvalidPrice) {
        return {};
    }

    std::scoped_lock ordersLock{ordersMutex_};

    auto it = orders_.find(order.GetOrderId());
    if (it == orders_.end()) {
        return {};
    }

    const OrderType orderType = it->second.order_->GetOrderType();
    CancelOrderInternal(order.GetOrderId());
    return AddOrderInternal(order.ToOrderPointer(orderType));
}

std::size_t Orderbook::Size() const {
    std::scoped_lock ordersLock{ordersMutex_};
    return orders_.size();
}

OrderbookLevelInfos Orderbook::GetOrderInfos() const {
    std::scoped_lock ordersLock{ordersMutex_};

    LevelInfos bidInfos, askInfos;
    bidInfos.reserve(bids_.size());
    askInfos.reserve(asks_.size());

    // Book is always uncrossed when ordersMutex_ is held, so data_[price]
    // holds the exact aggregate remaining volume for that side's price level.
    for (const auto& [price, _] : bids_) {
        bidInfos.push_back(LevelInfo{price, data_.at(price).quantity_});
    }

    for (const auto& [price, _] : asks_) {
        askInfos.push_back(LevelInfo{price, data_.at(price).quantity_});
    }

    return OrderbookLevelInfos{bidInfos, askInfos};
}

} // namespace orderbook
