// Two order book implementations sharing the same logical contents:
// top-of-book (best bid/ask) per symbol.
//
//  - MapOrderBook: std::map keyed by symbol string. Every update does a
//    string construction + red-black tree walk. Typical "just get it
//    working" code.
//  - ArrayOrderBook: flat array indexed by integer symbol id, one cache
//    line per symbol, no allocation, no branching beyond the store.
#pragma once

#include <cstdint>
#include <map>
#include <string>

namespace md {

struct Level {
    int64_t  bid_px_nano = 0;
    int64_t  ask_px_nano = 0;
    uint32_t bid_sz = 0;
    uint32_t ask_sz = 0;
    uint64_t last_seq = 0;
    uint64_t update_count = 0;
};

class MapOrderBook {
public:
    void update(const std::string& symbol, int64_t bid_px, uint32_t bid_sz,
                int64_t ask_px, uint32_t ask_sz, uint64_t seq) {
        Level& l = levels_[symbol];
        l.bid_px_nano = bid_px;
        l.bid_sz = bid_sz;
        l.ask_px_nano = ask_px;
        l.ask_sz = ask_sz;
        l.last_seq = seq;
        l.update_count++;
    }
    const Level* get(const std::string& symbol) const {
        auto it = levels_.find(symbol);
        return it == levels_.end() ? nullptr : &it->second;
    }
    uint64_t total_updates() const {
        uint64_t n = 0;
        for (auto& [k, v] : levels_) n += v.update_count;
        return n;
    }
private:
    std::map<std::string, Level> levels_;
};

class ArrayOrderBook {
public:
    void update(uint32_t instrument_id, int64_t bid_px, uint32_t bid_sz,
                int64_t ask_px, uint32_t ask_sz, uint64_t seq) {
        Slot& s = slots_[instrument_id & (kMaxInstruments - 1)];
        s.level.bid_px_nano = bid_px;
        s.level.bid_sz = bid_sz;
        s.level.ask_px_nano = ask_px;
        s.level.ask_sz = ask_sz;
        s.level.last_seq = seq;
        s.level.update_count++;
    }
    const Level& get(uint32_t instrument_id) const {
        return slots_[instrument_id & (kMaxInstruments - 1)].level;
    }
    uint64_t total_updates() const {
        uint64_t n = 0;
        for (auto& s : slots_) n += s.level.update_count;
        return n;
    }
private:
    struct alignas(64) Slot { Level level; };
    Slot slots_[kMaxInstruments] = {};
};

} // namespace md
