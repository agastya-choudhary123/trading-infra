// Mock market data feed: blasts quote updates over UDP loopback.
// Sends text or binary encoding of the same stream so baseline and
// optimized consumers see identical logical data.
//
// Usage: feed_generator [--text|--binary] [--rate MSGS_PER_SEC] [--count N] [--port P]
#include "protocol.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>

using namespace md;

int main(int argc, char** argv) {
    bool text = false;
    uint64_t rate = 100000;   // msgs/sec; 0 = unthrottled
    uint64_t count = 1000000;
    int port = 9901;

    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--text")) text = true;
        else if (!strcmp(argv[i], "--binary")) text = false;
        else if (!strcmp(argv[i], "--rate") && i + 1 < argc) rate = strtoull(argv[++i], nullptr, 10);
        else if (!strcmp(argv[i], "--count") && i + 1 < argc) count = strtoull(argv[++i], nullptr, 10);
        else if (!strcmp(argv[i], "--port") && i + 1 < argc) port = atoi(argv[++i]);
        else { fprintf(stderr, "unknown arg: %s\n", argv[i]); return 1; }
    }

    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    sockaddr_in dst{};
    dst.sin_family = AF_INET;
    dst.sin_port = htons(port);
    inet_pton(AF_INET, "127.0.0.1", &dst.sin_addr);

    std::mt19937_64 rng(42);
    std::uniform_int_distribution<uint32_t> sym(0, kNumSymbols - 1);
    std::uniform_int_distribution<int64_t> px(100000000000ll, 500000000000ll); // $100-$500
    std::uniform_int_distribution<uint32_t> sz(100, 10000);

    const uint64_t ns_per_msg = rate ? 1000000000ull / rate : 0;
    uint64_t next_send = now_ns();
    char buf[256];

    for (uint64_t seq = 1; seq <= count; seq++) {
        if (ns_per_msg) {
            while (now_ns() < next_send) { /* busy wait for precise pacing */ }
            next_send += ns_per_msg;
        }
        BinaryQuote q{};
        q.seq = seq;
        q.instrument_id = sym(rng);
        q.asset_class = AC_EQUITY;
        set_symbol(q, symbol_name(q.instrument_id));
        q.bid_px_nano = px(rng);
        q.ask_px_nano = q.bid_px_nano + 10000000; // 1 cent spread
        q.bid_sz = sz(rng);
        q.ask_sz = sz(rng);
        q.send_ts_ns = now_ns();

        ssize_t n;
        if (text) {
            int len = encode_text(q, buf, sizeof(buf));
            n = sendto(fd, buf, len, 0, (sockaddr*)&dst, sizeof(dst));
        } else {
            n = sendto(fd, &q, sizeof(q), 0, (sockaddr*)&dst, sizeof(dst));
        }
        if (n < 0 && errno != ENOBUFS) { perror("sendto"); return 1; }
    }

    // Signal end-of-stream: seq 0.
    BinaryQuote fin{};
    if (text) {
        set_symbol(fin, "END");
        int len = encode_text(fin, buf, sizeof(buf));
        sendto(fd, buf, len, 0, (sockaddr*)&dst, sizeof(dst));
    } else {
        sendto(fd, &fin, sizeof(fin), 0, (sockaddr*)&dst, sizeof(dst));
    }
    close(fd);
    fprintf(stderr, "feed_generator: sent %llu msgs (%s)\n",
            (unsigned long long)count, text ? "text" : "binary");
    return 0;
}
