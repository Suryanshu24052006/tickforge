#pragma once
// GoogleTest printers, so a failed EXPECT_EQ shows "Trade{taker=7 maker=3 ...}" and not raw bytes.
// They live in namespace tickforge so GoogleTest finds them by argument-dependent lookup.

#include <ostream>

#include "tickforge/types.hpp"

namespace tickforge {

inline const char* to_string(Side s) {
    return s == Side::Buy ? "Buy" : "Sell";
}

inline const char* to_string(Status s) {
    switch (s) {
        case Status::Ok:
            return "Ok";
        case Status::DuplicateId:
            return "DuplicateId";
        case Status::InvalidQty:
            return "InvalidQty";
        case Status::InvalidPrice:
            return "InvalidPrice";
        case Status::UnknownId:
            return "UnknownId";
        case Status::PriceOutOfRange:
            return "PriceOutOfRange";
        case Status::BookFull:
            return "BookFull";
    }
    return "?";
}

inline void PrintTo(Side s, std::ostream* os) {
    *os << to_string(s);
}
inline void PrintTo(Status s, std::ostream* os) {
    *os << to_string(s);
}

inline void PrintTo(const Trade& t, std::ostream* os) {
    *os << "Trade{taker=" << t.taker_id << " maker=" << t.maker_id << ' ' << to_string(t.taker_side)
        << " px=" << t.price << " qty=" << t.qty << '}';
}

inline void PrintTo(const ExecResult& r, std::ostream* os) {
    *os << "ExecResult{" << to_string(r.status) << " filled=" << r.filled << " rested=" << r.rested
        << '}';
}

inline void PrintTo(const LevelView& l, std::ostream* os) {
    *os << "Level{px=" << l.price << " qty=" << l.qty << " n=" << l.count << '}';
}

inline void PrintTo(const OrderView& o, std::ostream* os) {
    *os << "Order{" << to_string(o.side) << " px=" << o.price << " qty=" << o.qty << '}';
}

}  // namespace tickforge
