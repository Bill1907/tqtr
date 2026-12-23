#pragma once

#include <cstdint>

namespace tqtr {

struct Candle {
    int64_t time = 0;  // bar start, epoch seconds; 00:00 UTC of the trading date for daily bars
    double open = 0;
    double high = 0;
    double low = 0;
    double close = 0;
    double volume = 0;
};

}  // namespace tqtr
