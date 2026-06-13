# ITCH sample data

This directory is intentionally empty in the repository — **never commit market
data files** (they are multi-gigabyte and NASDAQ's to distribute, not ours).

## Where to get NASDAQ TotalView-ITCH 5.0 sample days

NASDAQ hosts free historical sample files at:

- https://emi.nasdaq.com/ITCH/Nasdaq%20ITCH/

Download any `*.NASDAQ_ITCH50.gz` file (e.g. `12302019.NASDAQ_ITCH50.gz`),
decompress it into this directory:

```sh
# ~5 GB compressed, ~12 GB decompressed
curl -O https://emi.nasdaq.com/ITCH/Nasdaq%20ITCH/12302019.NASDAQ_ITCH50.gz
gzip -d 12302019.NASDAQ_ITCH50.gz
```

The file format is the raw BinaryFILE framing: each message is preceded by a
2-byte big-endian length. The message layouts are specified in
[NASDAQ TotalView-ITCH 5.0](https://www.nasdaqtrader.com/content/technicalsupport/specifications/dataproducts/NQTVITCHspecification.pdf).

## Running the replay

```sh
./build/msvc-release/replay_itch data/12302019.NASDAQ_ITCH50 AAPL
```

The replay prints throughput (messages/sec), the final book depth snapshot,
total trades, and cross-checks (executed qty from E/C messages vs trade tape).
