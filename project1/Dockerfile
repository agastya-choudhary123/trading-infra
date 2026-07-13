# Linux benchmark environment for the market data feed.
# io_uring needs the syscalls allowed: run with
#   docker run --security-opt seccomp=unconfined ...
FROM ubuntu:24.04
RUN apt-get update && apt-get install -y --no-install-recommends \
    g++ make liburing-dev linux-tools-generic && \
    rm -rf /var/lib/apt/lists/*
WORKDIR /app
COPY Makefile .
COPY src/ src/
RUN make LDLIBS=-luring
COPY run_bench.sh .
CMD ["./run_bench.sh"]
