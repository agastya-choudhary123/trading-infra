// Wire protocol for the market data feed (v2: multi-asset).
//
// Two encodings of the same quote update:
//  - Text ("baseline"): pipe-delimited ASCII, forces the consumer to do
//    string parsing + allocation, like a naive JSON/CSV feed handler.
//  - Binary ("optimized"): fixed-size 64-byte POD, cache-line sized,
//    parseable in place with a single reinterpret_cast (zero-copy).
//
// v2 additions: asset_class tag, dynamic instrument ids (assigned by the
// feed source), and an inline 8-char symbol tag for human-readable books.
#pragma once

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>

namespace md {

constexpr int kMaxInstruments = 1024;   // power of two; book array size

enum AssetClass : uint8_t {
    AC_EQUITY = 0, AC_INDEX, AC_BOND, AC_OPTION, AC_FORWARD,
    AC_FUTURE, AC_CRYPTO, AC_SWAP, AC_FX,
    AC_COUNT
};

inline const char* asset_class_name(uint8_t c) {
    static const char* n[AC_COUNT] = {"EQUITY","INDEX","BOND","OPTION","FORWARD",
                                      "FUTURE","CRYPTO","SWAP","FX"};
    return c < AC_COUNT ? n[c] : "?";
}

// Fixed-size binary quote message. Exactly 64 bytes = one cache line.
struct alignas(64) BinaryQuote {
    uint64_t seq;           // monotonically increasing sequence number
    uint64_t send_ts_ns;    // sender CLOCK_MONOTONIC_RAW timestamp
    uint32_t instrument_id; // [0, kMaxInstruments)
    uint8_t  asset_class;   // AssetClass
    uint8_t  _pad[3];
    int64_t  bid_px_nano;   // price in 1e-9 units (fixed point)
    int64_t  ask_px_nano;
    uint32_t bid_sz;
    uint32_t ask_sz;
    char     symbol[8];     // fixed-width tag, not null-terminated if len==8
    uint64_t rx_ts_ns;      // zero on the wire; consumer stamps receive time
};
static_assert(sizeof(BinaryQuote) == 64);

// Text encoding:
// "Q|<seq>|<send_ts>|<CLASS>|<SYMBOL>|<bid_px>|<bid_sz>|<ask_px>|<ask_sz>\n"
inline int encode_text(const BinaryQuote& q, char* out, int cap) {
    char sym[9] = {};
    memcpy(sym, q.symbol, 8);
    return snprintf(out, cap, "Q|%llu|%llu|%s|%s|%lld|%u|%lld|%u\n",
                    (unsigned long long)q.seq, (unsigned long long)q.send_ts_ns,
                    asset_class_name(q.asset_class), sym,
                    (long long)q.bid_px_nano, q.bid_sz,
                    (long long)q.ask_px_nano, q.ask_sz);
}

inline void set_symbol(BinaryQuote& q, const char* s) {
    memset(q.symbol, 0, 8);
    size_t n = strlen(s);
    memcpy(q.symbol, s, n < 8 ? n : 8);   // fixed width, not null-terminated
}

inline int asset_class_from_name(const char* name, int len) {
    for (int i = 0; i < AC_COUNT; i++) {
        const char* n = asset_class_name(i);
        if ((int)strlen(n) == len && memcmp(n, name, len) == 0) return i;
    }
    return -1;
}

// Synthetic-feed symbol universe (benchmarks). Real feeds assign their own ids.
constexpr int kNumSymbols = 64;
inline const char* symbol_name(uint32_t id) {
    static const char* names[kNumSymbols] = {
        "AAPL","MSFT","GOOG","AMZN","NVDA","META","TSLA","AVGO",
        "JPM","V","WMT","XOM","UNH","MA","PG","COST",
        "HD","ORCL","CVX","MRK","ABBV","KO","PEP","BAC",
        "CRM","AMD","NFLX","TMO","LIN","ADBE","MCD","CSCO",
        "ACN","DHR","ABT","INTC","WFC","TXN","PM","VZ",
        "IBM","QCOM","AMGN","INTU","NOW","GE","CAT","UNP",
        "SPGI","LOW","HON","BA","AXP","NKE","RTX","PLD",
        "T","DE","ISRG","MDT","GS","BKNG","ELV","LMT"
    };
    return names[id % kNumSymbols];
}

inline uint64_t now_ns() {
    struct timespec ts;
#ifdef __linux__
    clock_gettime(CLOCK_MONOTONIC, &ts);
#else
    clock_gettime(CLOCK_MONOTONIC_RAW, &ts);
#endif
    return (uint64_t)ts.tv_sec * 1000000000ull + ts.tv_nsec;
}

} // namespace md
