// SPDX-License-Identifier: Apache-2.0
#include <bit>
#include <cmath>
#include <deque>
#include <limits>

#include "trading/series/ops.hpp"

namespace trading {
namespace detail {

std::string param_key(double v) {
    if (v == 0.0) v = 0.0;  // normalise -0.0
    return std::to_string(std::bit_cast<std::uint64_t>(v));
}
std::string param_key(std::int64_t v) { return std::to_string(v); }

bool checked_add(std::int64_t a, std::int64_t b, std::int64_t& out) noexcept {
    if ((b > 0 && a > std::numeric_limits<std::int64_t>::max() - b) ||
        (b < 0 && a < std::numeric_limits<std::int64_t>::min() - b))
        return false;
    out = a + b;
    return true;
}
bool checked_sub(std::int64_t a, std::int64_t b, std::int64_t& out) noexcept {
    if ((b < 0 && a > std::numeric_limits<std::int64_t>::max() + b) ||
        (b > 0 && a < std::numeric_limits<std::int64_t>::min() + b))
        return false;
    out = a - b;
    return true;
}
bool checked_mul(std::int64_t a, std::int64_t b, std::int64_t& out) noexcept {
    if (a == 0 || b == 0) {
        out = 0;
        return true;
    }
    const std::int64_t mx = std::numeric_limits<std::int64_t>::max();
    const std::int64_t mn = std::numeric_limits<std::int64_t>::min();
    if (a == -1) {
        if (b == mn) return false;
        out = -b;
        return true;
    }
    if (b == -1) {
        if (a == mn) return false;
        out = -a;
        return true;
    }
    if (a > 0 ? (b > 0 ? a > mx / b : b < mn / a) : (b > 0 ? a < mn / b : a < mx / b)) return false;
    out = a * b;
    return true;
}

template <class T>
class ConstNode final : public TypedNode<T> {
public:
    explicit ConstNode(T v) : v_(v) {}
    void evaluate(Graph&, std::int64_t i) override { this->col.set(i, Value<T>::of(v_)); }

private:
    T v_;
};

template <>
Series<double> constant<double>(Graph* g, double v) {
    if (!g) return {};
    return {g, g->add(std::make_unique<ConstNode<double>>(v), "const_d#" + param_key(v))};
}
template <>
Series<std::int64_t> constant<std::int64_t>(Graph* g, std::int64_t v) {
    if (!g) return {};
    return {g, g->add(std::make_unique<ConstNode<std::int64_t>>(v), "const_i#" + param_key(v))};
}
template <>
Series<bool> constant<bool>(Graph* g, bool v) {
    if (!g) return {};
    return {g, g->add(std::make_unique<ConstNode<bool>>(v), std::string("const_b#") + (v ? "1" : "0"))};
}
template <>
Series<Color> constant<Color>(Graph* g, Color v) {
    if (!g) return {};
    return {g, g->add(std::make_unique<ConstNode<Color>>(v), "const_c#" + std::to_string(v.packed()))};
}

template <class T>
class LagNode final : public TypedNode<T> {
public:
    LagNode(std::uint64_t src, std::int64_t n) : src_(src), n_(n) {}
    void evaluate(Graph& g, std::int64_t i) override { this->col.set(i, g.typed<T>(src_)->get(i - n_)); }

private:
    std::uint64_t src_;
    std::int64_t n_;
};

struct BarsSinceState {
    std::int64_t last_true{-1};
};
class BarsSinceNode final : public StatefulNode<std::int64_t, BarsSinceState> {
public:
    explicit BarsSinceNode(std::uint64_t c) : c_(c) {}
    void evaluate(Graph& g, std::int64_t i) override {
        const auto v = g.typed<bool>(c_)->get(i);
        if (v.is_true()) st_.last_true = i;
        col.set(i, st_.last_true >= 0 ? Value<std::int64_t>::of(i - st_.last_true) : Value<std::int64_t>{});
    }

private:
    std::uint64_t c_;
};

struct ValueWhenState {
    std::deque<double> values;  // most recent first
};
class ValueWhenNode final : public StatefulNode<double, ValueWhenState> {
public:
    ValueWhenNode(std::uint64_t c, std::uint64_t s, std::int64_t occ) : c_(c), s_(s), occ_(occ) {}
    void evaluate(Graph& g, std::int64_t i) override {
        if (g.typed<bool>(c_)->get(i).is_true()) {
            st_.values.push_front(g.typed<double>(s_)->col.raw(i));
            if (static_cast<std::int64_t>(st_.values.size()) > occ_ + 1) st_.values.pop_back();
        }
        if (static_cast<std::int64_t>(st_.values.size()) > occ_) col.set_raw(i, st_.values[static_cast<std::size_t>(occ_)]);
        else col.set(i, {});
    }

private:
    std::uint64_t c_, s_;
    std::int64_t occ_;
};

struct CumState {
    double sum{0};
    double comp{0};
    bool any{false};
};
class CumNode final : public StatefulNode<double, CumState> {
public:
    explicit CumNode(std::uint64_t s) : s_(s) {}
    void evaluate(Graph& g, std::int64_t i) override {
        const double x = g.typed<double>(s_)->col.raw(i);
        if (std::isfinite(x)) {
            const double y = x - st_.comp;
            const double t = st_.sum + y;
            st_.comp = (t - st_.sum) - y;
            st_.sum = t;
            st_.any = true;
        }
        if (st_.any) col.set_raw(i, st_.sum);
        else col.set(i, {});
    }

private:
    std::uint64_t s_;
};

template <class T>
Result<Series<T>> make_lag(const Series<T>& s, std::int64_t bars, const char* name) {
    if (!s.raw_id()) return Error(ErrorCode::InvalidArgument, "null series", "series");
    if (bars < 0 || bars > 100000) return Error(ErrorCode::InvalidArgument, std::string(name) + ": bars out of range", "series");
    Graph* g = s.graph();
    auto n = std::make_unique<LagNode<T>>(s.raw_id(), bars);
    n->post = g->depends_late(s.raw_id());
    n->lookback = bars;
    const auto id = g->add(std::move(n), std::string(name) + "#" + std::to_string(s.raw_id()) + "#" + std::to_string(bars));
    if (!id) return Error(ErrorCode::InvalidConfiguration, "graph is frozen", "series");
    return Series<T>(g, id);
}

}  // namespace detail

using detail::make_binary;
using detail::make_unary;

namespace {
inline Value<double> vd(double x) { return Value<double>::of(x); }

template <class Op>
Series<double> arith(const Series<double>& a, const Series<double>& b, const char* key, Op op) {
    return make_binary<double, double, double>(a, b, key,
                                               [op](detail::Graph& g, const Value<double>& x, const Value<double>& y) {
                                                   if (!x.has_value() || !y.has_value()) return Value<double>{};
                                                   return op(g, x.value(), y.value());
                                               });
}
template <class Op>
Series<double> arith_s(const Series<double>& a, double b, const char* key, Op op) {
    if (!a) return {};
    return arith(a, detail::constant<double>(a.graph(), b), key, op);
}
template <class Op>
Series<double> arith_s(double a, const Series<double>& b, const char* key, Op op) {
    if (!b) return {};
    return arith(detail::constant<double>(b.graph(), a), b, key, op);
}

auto add_op = [](detail::Graph&, double x, double y) { return vd(x + y); };
auto sub_op = [](detail::Graph&, double x, double y) { return vd(x - y); };
auto mul_op = [](detail::Graph&, double x, double y) { return vd(x * y); };
auto div_op = [](detail::Graph& g, double x, double y) {
    if (y == 0.0) {
        ++g.diag_division_by_zero;
        return Value<double>{};
    }
    return vd(x / y);
};
auto mod_op = [](detail::Graph& g, double x, double y) {
    if (y == 0.0) {
        ++g.diag_division_by_zero;
        return Value<double>{};
    }
    return vd(std::fmod(x, y));
};

template <class Op>
Series<std::int64_t> iarith(const Series<std::int64_t>& a, const Series<std::int64_t>& b, const char* key, Op op) {
    return make_binary<std::int64_t, std::int64_t, std::int64_t>(
        a, b, key, [op](detail::Graph& g, const Value<std::int64_t>& x, const Value<std::int64_t>& y) {
            if (!x.has_value() || !y.has_value()) return Value<std::int64_t>{};
            return op(g, x.value(), y.value());
        });
}

template <class Cmp>
Series<bool> compare(const Series<double>& a, const Series<double>& b, const char* key, Cmp cmp) {
    return make_binary<bool, double, double>(a, b, key,
                                             [cmp](detail::Graph&, const Value<double>& x, const Value<double>& y) {
                                                 if (!x.has_value() || !y.has_value()) return Value<bool>{};
                                                 return Value<bool>::of(cmp(x.value(), y.value()));
                                             });
}
template <class Cmp>
Series<bool> compare_s(const Series<double>& a, double b, const char* key, Cmp cmp) {
    if (!a) return {};
    return compare(a, detail::constant<double>(a.graph(), b), key, cmp);
}
}  // namespace

Series<double> operator+(const Series<double>& a, const Series<double>& b) { return arith(a, b, "add", add_op); }
Series<double> operator-(const Series<double>& a, const Series<double>& b) { return arith(a, b, "sub", sub_op); }
Series<double> operator*(const Series<double>& a, const Series<double>& b) { return arith(a, b, "mul", mul_op); }
Series<double> operator/(const Series<double>& a, const Series<double>& b) { return arith(a, b, "div", div_op); }
Series<double> operator%(const Series<double>& a, const Series<double>& b) { return arith(a, b, "mod", mod_op); }
Series<double> operator+(const Series<double>& a, double b) { return arith_s(a, b, "add", add_op); }
Series<double> operator-(const Series<double>& a, double b) { return arith_s(a, b, "sub", sub_op); }
Series<double> operator*(const Series<double>& a, double b) { return arith_s(a, b, "mul", mul_op); }
Series<double> operator/(const Series<double>& a, double b) { return arith_s(a, b, "div", div_op); }
Series<double> operator+(double a, const Series<double>& b) { return arith_s(a, b, "add", add_op); }
Series<double> operator-(double a, const Series<double>& b) { return arith_s(a, b, "sub", sub_op); }
Series<double> operator*(double a, const Series<double>& b) { return arith_s(a, b, "mul", mul_op); }
Series<double> operator/(double a, const Series<double>& b) { return arith_s(a, b, "div", div_op); }
Series<double> operator-(const Series<double>& a) {
    return make_unary<double, double>(a, "neg", [](const Value<double>& x) {
        return x.has_value() ? vd(-x.value()) : Value<double>{};
    });
}
Series<double> operator+(const Series<double>& a) { return a; }

Series<std::int64_t> operator+(const Series<std::int64_t>& a, const Series<std::int64_t>& b) {
    return iarith(a, b, "iadd", [](detail::Graph& g, std::int64_t x, std::int64_t y) {
        std::int64_t r;
        if (!detail::checked_add(x, y, r)) {
            ++g.diag_overflow;
            return Value<std::int64_t>{};
        }
        return Value<std::int64_t>::of(r);
    });
}
Series<std::int64_t> operator-(const Series<std::int64_t>& a, const Series<std::int64_t>& b) {
    return iarith(a, b, "isub", [](detail::Graph& g, std::int64_t x, std::int64_t y) {
        std::int64_t r;
        if (!detail::checked_sub(x, y, r)) {
            ++g.diag_overflow;
            return Value<std::int64_t>{};
        }
        return Value<std::int64_t>::of(r);
    });
}
Series<std::int64_t> operator*(const Series<std::int64_t>& a, const Series<std::int64_t>& b) {
    return iarith(a, b, "imul", [](detail::Graph& g, std::int64_t x, std::int64_t y) {
        std::int64_t r;
        if (!detail::checked_mul(x, y, r)) {
            ++g.diag_overflow;
            return Value<std::int64_t>{};
        }
        return Value<std::int64_t>::of(r);
    });
}
Series<std::int64_t> operator/(const Series<std::int64_t>& a, const Series<std::int64_t>& b) {
    return iarith(a, b, "idiv", [](detail::Graph& g, std::int64_t x, std::int64_t y) {
        if (y == 0) {
            ++g.diag_division_by_zero;
            return Value<std::int64_t>{};
        }
        if (x == std::numeric_limits<std::int64_t>::min() && y == -1) {
            ++g.diag_overflow;
            return Value<std::int64_t>{};
        }
        return Value<std::int64_t>::of(x / y);
    });
}
Series<std::int64_t> operator%(const Series<std::int64_t>& a, const Series<std::int64_t>& b) {
    return iarith(a, b, "imod", [](detail::Graph& g, std::int64_t x, std::int64_t y) {
        if (y == 0) {
            ++g.diag_division_by_zero;
            return Value<std::int64_t>{};
        }
        if (y == -1) return Value<std::int64_t>::of(0);
        return Value<std::int64_t>::of(x % y);
    });
}

Series<bool> operator<(const Series<double>& a, const Series<double>& b) { return compare(a, b, "lt", std::less<>{}); }
Series<bool> operator<=(const Series<double>& a, const Series<double>& b) { return compare(a, b, "le", std::less_equal<>{}); }
Series<bool> operator>(const Series<double>& a, const Series<double>& b) { return compare(a, b, "gt", std::greater<>{}); }
Series<bool> operator>=(const Series<double>& a, const Series<double>& b) {
    return compare(a, b, "ge", std::greater_equal<>{});
}
Series<bool> operator==(const Series<double>& a, const Series<double>& b) { return compare(a, b, "eq", std::equal_to<>{}); }
Series<bool> operator!=(const Series<double>& a, const Series<double>& b) {
    return compare(a, b, "ne", std::not_equal_to<>{});
}
Series<bool> operator<(const Series<double>& a, double b) { return compare_s(a, b, "lt", std::less<>{}); }
Series<bool> operator<=(const Series<double>& a, double b) { return compare_s(a, b, "le", std::less_equal<>{}); }
Series<bool> operator>(const Series<double>& a, double b) { return compare_s(a, b, "gt", std::greater<>{}); }
Series<bool> operator>=(const Series<double>& a, double b) { return compare_s(a, b, "ge", std::greater_equal<>{}); }
Series<bool> operator==(const Series<double>& a, double b) { return compare_s(a, b, "eq", std::equal_to<>{}); }
Series<bool> operator!=(const Series<double>& a, double b) { return compare_s(a, b, "ne", std::not_equal_to<>{}); }

Series<bool> operator&&(const Series<bool>& a, const Series<bool>& b) {
    return make_binary<bool, bool, bool>(a, b, "and", [](detail::Graph&, const Value<bool>& x, const Value<bool>& y) {
        if ((x.has_value() && !x.value()) || (y.has_value() && !y.value())) return Value<bool>::of(false);
        if (!x.has_value() || !y.has_value()) return Value<bool>{};
        return Value<bool>::of(true);
    });
}
Series<bool> operator||(const Series<bool>& a, const Series<bool>& b) {
    return make_binary<bool, bool, bool>(a, b, "or", [](detail::Graph&, const Value<bool>& x, const Value<bool>& y) {
        if (x.is_true() || y.is_true()) return Value<bool>::of(true);
        if (!x.has_value() || !y.has_value()) return Value<bool>{};
        return Value<bool>::of(false);
    });
}
Series<bool> operator!(const Series<bool>& a) {
    return make_unary<bool, bool>(a, "not", [](const Value<bool>& x) {
        return x.has_value() ? Value<bool>::of(!x.value()) : Value<bool>{};
    });
}

Series<double> select(const Series<bool>& cond, const Series<double>& a, const Series<double>& b) {
    return detail::make_ternary<double, bool, double, double>(
        cond, a, b, "select", [](const Value<bool>& c, const Value<double>& x, const Value<double>& y) {
            return c.is_true() ? x : y;
        });
}
Series<double> select(const Series<bool>& cond, const Series<double>& a, double b) {
    if (!cond.raw_id()) return {};
    return select(cond, a, detail::constant<double>(cond.graph(), b));
}
Series<double> select(const Series<bool>& cond, double a, const Series<double>& b) {
    if (!cond.raw_id()) return {};
    return select(cond, detail::constant<double>(cond.graph(), a), b);
}
Series<double> select(const Series<bool>& cond, double a, double b) {
    if (!cond.raw_id()) return {};
    return select(cond, detail::constant<double>(cond.graph(), a), detail::constant<double>(cond.graph(), b));
}
Series<Color> select(const Series<bool>& cond, const Series<Color>& a, const Series<Color>& b) {
    return detail::make_ternary<Color, bool, Color, Color>(
        cond, a, b, "select_c", [](const Value<bool>& c, const Value<Color>& x, const Value<Color>& y) {
            return c.is_true() ? x : y;
        });
}
Series<Color> select(const Series<bool>& cond, Color a, Color b) {
    if (!cond.raw_id()) return {};
    return select(cond, detail::constant<Color>(cond.graph(), a), detail::constant<Color>(cond.graph(), b));
}
Series<bool> select(const Series<bool>& cond, const Series<bool>& a, const Series<bool>& b) {
    return detail::make_ternary<bool, bool, bool, bool>(
        cond, a, b, "select_b", [](const Value<bool>& c, const Value<bool>& x, const Value<bool>& y) {
            return c.is_true() ? x : y;
        });
}

Series<double> nz(const Series<double>& s, double replacement) {
    if (!s) return {};
    return nz(s, detail::constant<double>(s.graph(), replacement));
}
Series<double> nz(const Series<double>& s, const Series<double>& replacement) {
    return make_binary<double, double, double>(s, replacement, "nz",
                                               [](detail::Graph&, const Value<double>& x, const Value<double>& r) {
                                                   return x.has_value() ? x : r;
                                               });
}
Series<double> to_double(const Series<std::int64_t>& s) {
    return make_unary<double, std::int64_t>(s, "to_double", [](const Value<std::int64_t>& x) {
        return x.has_value() ? vd(static_cast<double>(x.value())) : Value<double>{};
    });
}
Series<double> abs(const Series<double>& s) {
    return make_unary<double, double>(s, "abs", [](const Value<double>& x) {
        return x.has_value() ? vd(std::fabs(x.value())) : Value<double>{};
    });
}
Series<double> max(const Series<double>& a, const Series<double>& b) {
    return arith(a, b, "max", [](detail::Graph&, double x, double y) { return vd(x > y ? x : y); });
}
Series<double> min(const Series<double>& a, const Series<double>& b) {
    return arith(a, b, "min", [](detail::Graph&, double x, double y) { return vd(x < y ? x : y); });
}
Series<bool> is_missing(const Series<double>& s) {
    return make_unary<bool, double>(s, "is_missing", [](const Value<double>& x) { return Value<bool>::of(!x.has_value()); });
}

Result<Series<double>> lag(const Series<double>& s, std::int64_t bars) { return detail::make_lag(s, bars, "lag"); }
Result<Series<bool>> lag(const Series<bool>& s, std::int64_t bars) { return detail::make_lag(s, bars, "lag_b"); }
Result<Series<double>> change(const Series<double>& s, std::int64_t bars) {
    if (bars < 1) return Error(ErrorCode::InvalidArgument, "change: bars must be >= 1", "series");
    TRADING_TRY_ASSIGN(l, lag(s, bars));
    return s - l;
}
Result<Series<double>> roc(const Series<double>& s, std::int64_t bars) {
    if (bars < 1) return Error(ErrorCode::InvalidArgument, "roc: bars must be >= 1", "series");
    TRADING_TRY_ASSIGN(l, lag(s, bars));
    return 100.0 * (s / l - 1.0);
}
Series<std::int64_t> barssince(const Series<bool>& cond) {
    if (!cond.raw_id()) return {};
    auto* g = cond.graph();
    auto n = std::make_unique<detail::BarsSinceNode>(cond.raw_id());
    n->post = g->depends_late(cond.raw_id());
    return {g, g->add(std::move(n), "barssince#" + std::to_string(cond.raw_id()))};
}
Result<Series<double>> value_when(const Series<bool>& cond, const Series<double>& source, std::int64_t occurrence) {
    if (!cond.raw_id() || !source) return Error(ErrorCode::InvalidArgument, "null series", "series");
    if (cond.graph() != source.graph()) return Error(ErrorCode::InvalidArgument, "mixed graphs", "series");
    if (occurrence < 0 || occurrence > 10000) return Error(ErrorCode::InvalidArgument, "occurrence out of range", "series");
    auto* g = cond.graph();
    auto n = std::make_unique<detail::ValueWhenNode>(cond.raw_id(), source.raw_id(), occurrence);
    n->post = g->depends_late(cond.raw_id()) || g->depends_late(source.raw_id());
    const auto id = g->add(std::move(n), "value_when#" + std::to_string(cond.raw_id()) + "#" +
                                             std::to_string(source.raw_id()) + "#" + std::to_string(occurrence));
    if (!id) return Error(ErrorCode::InvalidConfiguration, "graph is frozen", "series");
    return Series<double>(g, id);
}
Series<double> cum(const Series<double>& s) {
    if (!s) return {};
    auto* g = s.graph();
    auto n = std::make_unique<detail::CumNode>(s.raw_id());
    n->post = g->depends_late(s.raw_id());
    return {g, g->add(std::move(n), "cum#" + std::to_string(s.raw_id()))};
}
Series<Color> color_if(const Series<bool>& cond, Color when_true, Color when_false) {
    return make_unary<Color, bool>(cond, "color_if#" + std::to_string(when_true.packed()) + "#" + std::to_string(when_false.packed()),
                                   [when_true, when_false](const Value<bool>& c) {
                                       if (!c.has_value()) return Value<Color>{};
                                       return Value<Color>::of(c.value() ? when_true : when_false);
                                   });
}

}  // namespace trading
