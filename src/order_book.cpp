#include "order_book.hpp"
#include <iostream>

OrderBook::OrderBook(size_t max_orders) : memory_pool_(max_orders) {
    order_map_.reserve(max_orders);
}

void OrderBook::process_order(const OrderCommand& cmd) {
    if (cmd.type == OrderType::Cancel) {
        cancel_order(cmd.id);
    } else {
        // Create a mutable copy of the quantity so the matching engine can decrement it
        Quantity remaining_qty = cmd.qty;
        
        match(cmd.price, remaining_qty, cmd.side);
        
        // If not fully filled, add the remaining quantity to the book
        if (remaining_qty > 0) {
            add_limit_order(cmd.id, cmd.price, remaining_qty, cmd.side);
        }
    }
}

void OrderBook::match(Price price, Quantity& qty, Side side) {
    if (side == Side::Buy) {
        while (qty > 0 && !asks_.empty()) {
            auto best_ask = asks_.begin();
            if (best_ask->first > price) break; // No match possible

            PriceLevel& level = best_ask->second;
            while (qty > 0 && level.head_idx != -1) {
                Order& top_order = memory_pool_.get(level.head_idx);
                
                Quantity fill_qty = std::min(qty, top_order.qty);
                qty -= fill_qty;
                top_order.qty -= fill_qty;
                level.total_qty -= fill_qty;

                if (top_order.qty == 0) {
                    // Order fully filled, remove from list
                    int32_t next_idx = top_order.next_idx;
                    order_map_.erase(top_order.id);
                    memory_pool_.deallocate(level.head_idx);
                    
                    level.head_idx = next_idx;
                    if (level.head_idx != -1) {
                        memory_pool_.get(level.head_idx).prev_idx = -1;
                    } else {
                        level.tail_idx = -1;
                    }
                }
            }
            if (level.head_idx == -1) {
                asks_.erase(best_ask);
            }
        }
    } else {
        // Mirrored logic for Side::Sell against bids_
        while (qty > 0 && !bids_.empty()) {
            auto best_bid = bids_.begin();
            if (best_bid->first < price) break;

            PriceLevel& level = best_bid->second;
            while (qty > 0 && level.head_idx != -1) {
                Order& top_order = memory_pool_.get(level.head_idx);
                
                Quantity fill_qty = std::min(qty, top_order.qty);
                qty -= fill_qty;
                top_order.qty -= fill_qty;
                level.total_qty -= fill_qty;

                if (top_order.qty == 0) {
                    int32_t next_idx = top_order.next_idx;
                    order_map_.erase(top_order.id);
                    memory_pool_.deallocate(level.head_idx);
                    
                    level.head_idx = next_idx;
                    if (level.head_idx != -1) {
                        memory_pool_.get(level.head_idx).prev_idx = -1;
                    } else {
                        level.tail_idx = -1;
                    }
                }
            }
            if (level.head_idx == -1) {
                bids_.erase(best_bid);
            }
        }
    }
}

void OrderBook::add_limit_order(OrderId id, Price price, Quantity qty, Side side) {
    int32_t new_idx = memory_pool_.allocate();
    Order& order = memory_pool_.get(new_idx);
    order.id = id;
    order.price = price;
    order.qty = qty;
    order.side = side;
    order.next_idx = -1;

    order_map_[id] = new_idx;

    PriceLevel* level;
    if (side == Side::Buy) {
        level = &bids_[price];
    } else {
        level = &asks_[price];
    }

    if (level->tail_idx == -1) {
        level->head_idx = new_idx;
        level->tail_idx = new_idx;
        order.prev_idx = -1;
    } else {
        Order& tail_order = memory_pool_.get(level->tail_idx);
        tail_order.next_idx = new_idx;
        order.prev_idx = level->tail_idx;
        level->tail_idx = new_idx;
    }
    level->total_qty += qty;
}

void OrderBook::cancel_order(OrderId id) {
    auto it = order_map_.find(id);
    if (it == order_map_.end()) return;

    int32_t idx = it->second;
    Order& order = memory_pool_.get(idx);
    
    PriceLevel* level = (order.side == Side::Buy) ? &bids_[order.price] : &asks_[order.price];
    
    // Splice out of doubly linked list O(1)
    if (order.prev_idx != -1) {
        memory_pool_.get(order.prev_idx).next_idx = order.next_idx;
    } else {
        level->head_idx = order.next_idx;
    }

    if (order.next_idx != -1) {
        memory_pool_.get(order.next_idx).prev_idx = order.prev_idx;
    } else {
        level->tail_idx = order.prev_idx;
    }

    level->total_qty -= order.qty;
    if (level->head_idx == -1) {
        if (order.side == Side::Buy) bids_.erase(order.price);
        else asks_.erase(order.price);
    }

    order_map_.erase(it);
    memory_pool_.deallocate(idx);
}