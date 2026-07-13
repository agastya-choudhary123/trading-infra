#!/usr/bin/env python3
"""Real market data -> binary UDP bridge for the C++ feed consumer.

Streams every asset class the consumer's protocol knows about:

  CRYPTO   Coinbase Exchange WebSocket ticker (real-time, no API key)
  EQUITY   Yahoo Finance polling (real quotes; delayed/last-close off-hours)
  INDEX    Yahoo Finance (^GSPC, ^NDX, ^VIX, ^DJI)
  BOND     Yahoo Finance treasury yields (^IRX, ^FVX, ^TNX, ^TYX) quoted as yield%
  FUTURE   Yahoo Finance futures (ES=F, NQ=F, CL=F, GC=F, ZN=F)
  FX       Yahoo Finance spot (EURUSD=X, GBPUSD=X, USDJPY=X)
  OPTION   Yahoo Finance option chain, near-the-money SPY calls (real bid/ask)
  FORWARD  DERIVED: FX forwards from real spot + covered interest parity
           using real treasury yields (no free public forward feed exists)
  SWAP     DERIVED: par-swap-rate proxy bootstrapped from the real treasury
           curve (real-time swap quotes are dealer/paid-feed only)

Wire format matches protocol.h BinaryQuote (64 bytes, little-endian):
  u64 seq | u64 send_ts_ns | u32 instrument_id | u8 class | 3x pad |
  i64 bid_px_nano | i64 ask_px_nano | u32 bid_sz | u32 ask_sz |
  char[8] symbol | u64 rx_ts_ns(0)

Usage: python feed_bridge.py [--port 9910] [--duration 60]
"""
import argparse
import asyncio
import json
import socket
import struct
import time

AC = {"EQUITY": 0, "INDEX": 1, "BOND": 2, "OPTION": 3, "FORWARD": 4,
      "FUTURE": 5, "CRYPTO": 6, "SWAP": 7, "FX": 8}

FMT = "<QQIB3xqqII8sQ"
assert struct.calcsize(FMT) == 64

class Bridge:
    def __init__(self, port):
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.dst = ("127.0.0.1", port)
        self.seq = 0
        self.ids = {}          # (class, symbol) -> instrument id
        self.sent = 0

    def iid(self, cls, symbol):
        key = (cls, symbol)
        if key not in self.ids:
            self.ids[key] = len(self.ids) + 1
            print(f"  id {self.ids[key]:3d} = {cls:8s} {symbol}")
        return self.ids[key]

    def send(self, cls, symbol, bid, ask, bid_sz=0, ask_sz=0):
        if bid is None and ask is None:
            return
        bid = bid or ask
        ask = ask or bid
        self.seq += 1
        now = time.clock_gettime_ns(time.CLOCK_MONOTONIC_RAW)
        pkt = struct.pack(FMT, self.seq, now, self.iid(cls, symbol), AC[cls],
                          int(bid * 1e9), int(ask * 1e9),
                          int(bid_sz or 0), int(ask_sz or 0),
                          symbol[:8].encode().ljust(8, b"\0"), 0)
        self.sock.sendto(pkt, self.dst)
        self.sent += 1


async def coinbase_crypto(b: Bridge, stop):
    """Real-time crypto ticker via public Coinbase Exchange WebSocket."""
    import websockets
    products = ["BTC-USD", "ETH-USD", "SOL-USD", "DOGE-USD"]
    sub = {"type": "subscribe", "product_ids": products, "channels": ["ticker"]}
    while not stop.is_set():
        try:
            async with websockets.connect("wss://ws-feed.exchange.coinbase.com",
                                          ping_interval=20) as ws:
                await ws.send(json.dumps(sub))
                while not stop.is_set():
                    msg = json.loads(await asyncio.wait_for(ws.recv(), timeout=5))
                    if msg.get("type") == "ticker":
                        b.send("CRYPTO", msg["product_id"].replace("-USD", ""),
                               float(msg["best_bid"]), float(msg["best_ask"]),
                               float(msg.get("best_bid_size", 0) or 0) * 1000,
                               float(msg.get("best_ask_size", 0) or 0) * 1000)
        except asyncio.TimeoutError:
            continue
        except Exception as e:
            print(f"coinbase reconnect: {e}")
            await asyncio.sleep(1)


def yahoo_snapshot():
    """One polling pass over Yahoo Finance for all non-crypto classes.
    Returns list of (class, symbol, bid, ask, bid_sz, ask_sz)."""
    import yfinance as yf
    out = []
    universe = {
        "EQUITY": ["AAPL", "MSFT", "NVDA", "TSLA"],
        "INDEX":  ["^GSPC", "^NDX", "^VIX", "^DJI"],
        "BOND":   ["^IRX", "^FVX", "^TNX", "^TYX"],   # treasury yields (%)
        "FUTURE": ["ES=F", "NQ=F", "CL=F", "GC=F", "ZN=F"],
        "FX":     ["EURUSD=X", "GBPUSD=X", "USDJPY=X"],
    }
    yields = {}
    for cls, syms in universe.items():
        for s in syms:
            try:
                fi = yf.Ticker(s).fast_info
                last = fi.last_price
                if last is None:
                    continue
                # Yahoo rarely exposes live bid/ask off-hours; synthesize a
                # 1bp spread around the real last price and mark sizes 0.
                out.append((cls, s.replace("=X", "").replace("^", "").replace("=F", "F"),
                            last * 0.99995, last * 1.00005, 0, 0))
                if cls == "BOND":
                    yields[s] = last / 100.0
            except Exception:
                continue

    # OPTION: real near-the-money SPY call bid/ask from the Yahoo chain.
    try:
        import math
        spy = yf.Ticker("SPY")
        spot = spy.fast_info.last_price
        chain = spy.option_chain(spy.options[0]).calls
        atm = chain.iloc[(chain["strike"] - spot).abs().argsort()[:2]]
        for _, r in atm.iterrows():
            if r["bid"] and r["ask"]:
                out.append(("OPTION", f"SPY{int(r['strike'])}C",
                            float(r["bid"]), float(r["ask"]),
                            int(r.get("volume") or 0), int(r.get("openInterest") or 0)))
    except Exception as e:
        print(f"options fetch failed: {e}")

    # DERIVED instruments from real inputs:
    eur = next((x for x in out if x[1] == "EURUSD"), None)
    r_usd_3m = yields.get("^IRX")
    if eur and r_usd_3m is not None:
        # FORWARD: 3M EURUSD forward via covered interest parity,
        # F = S * (1 + r_usd * t) / (1 + r_eur * t); ECB deposit rate approx.
        r_eur_3m = 0.02
        t = 0.25
        f = eur[2] * (1 + r_usd_3m * t) / (1 + r_eur_3m * t)
        out.append(("FORWARD", "EURUSD3M", f * 0.99995, f * 1.00005, 0, 0))
    if all(k in yields for k in ("^FVX", "^TNX")):
        # SWAP: crude 10Y par-swap proxy = 10Y treasury + typical swap spread.
        swap10 = yields["^TNX"] * 100 + 0.02
        out.append(("SWAP", "USDSW10Y", swap10 - 0.005, swap10 + 0.005, 0, 0))
    return out


async def yahoo_poller(b: Bridge, stop, interval=5.0):
    loop = asyncio.get_event_loop()
    while not stop.is_set():
        try:
            snap = await loop.run_in_executor(None, yahoo_snapshot)
            for row in snap:
                b.send(*row)
        except Exception as e:
            print(f"yahoo poll failed: {e}")
        await asyncio.sleep(interval)


async def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", type=int, default=9910)
    ap.add_argument("--duration", type=float, default=60)
    args = ap.parse_args()

    b = Bridge(args.port)
    stop = asyncio.Event()
    print(f"feed_bridge -> udp:{args.port} for {args.duration}s")
    tasks = [asyncio.create_task(coinbase_crypto(b, stop)),
             asyncio.create_task(yahoo_poller(b, stop))]
    await asyncio.sleep(args.duration)
    stop.set()
    for t in tasks:
        t.cancel()
    print(f"done: sent {b.sent} quotes across {len(b.ids)} instruments")

if __name__ == "__main__":
    asyncio.run(main())
