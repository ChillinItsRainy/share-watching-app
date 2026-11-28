// SPDX-License-Identifier: Apache-2.0
// Technical-analysis nodes with the pinned semantics of NTF spec §9.3.
#include <algorithm>
#include <cmath>
#include <limits>

#include "trading/ta/ta.hpp"

namespace trading {
namespace {

using detail::Graph;
using detail::StatefulNode;
using detail::TypedNode;

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
constexpr std::int64_t kMaxLength = 100000;

Result<void> check_length(std::int64_t n, const char* fn) {
    if (n < 1 || n > kMaxLength)
        return Error(ErrorCode::InvalidArgument, std::string(fn) + ": length must be in [1, 100000]", "ta");
    return {};
}

Result<void> check_series(const Series<double>& s, const char* fn) {
    if (!s) return Error(ErrorCode::InvalidArgument, std::string(fn) + ": null source series", "ta");
    return {};
}

template <class N>
Result<Series<double>> add_node(Graph* g, std::unique_ptr<N> node, std::initializer_list<std::uint64_t> deps,
                                const std::string& key) {
    bool late = false;
    for (auto d : deps) late = late || g->depends_late(d);
    node->post = late;
    const auto id = g->add(std::move(node), key);
    if (!id) return Error(ErrorCode::InvalidConfiguration, "series graph is frozen", "ta");
    return Series<double>(g, id);
}

std::string k(const char* fn, std::initializer_list<std::uint64_t> ids, std::initializer_list<std::string> params = {}) {
    std::string s(fn);
    for (auto id : ids) s += "#" + std::to_string(id);
    for (const auto& p : params) s += "#" + p;
    return s;
}

// ---------------------------------------------------------------- SMA
struct SmaState {
    double sum{0}, comp{0};
    std::int64_t missing{0};
};
class SmaNode final : public StatefulNode<double, SmaState> {
public:
    SmaNode(std::uint64_t s, std::int64_t n) : s_(s), n_(n) { lookback = n; }
    void evaluate(Graph& g, std::int64_t i) override {
        const auto& src = g.typed<double>(s_)->col;
        if (i > 0 && i % 2048 == 0) {  // exact recompute bounds floating-point drift
            st_ = SmaState{};
            for (std::int64_t j = std::max<std::int64_t>(0, i - n_); j < i; ++j) add(src.raw(j));
        }
        add(src.raw(i));
        if (i - n_ >= 0) remove(src.raw(i - n_));
        if (i >= n_ - 1 && st_.missing == 0) col.set_raw(i, st_.sum / static_cast<double>(n_));
        else col.set(i, {});
    }

private:
    void add(double x) {
        if (!std::isfinite(x)) {
            ++st_.missing;
            return;
        }
        const double y = x - st_.comp;
        const double t = st_.sum + y;
        st_.comp = (t - st_.sum) - y;
        st_.sum = t;
    }
    void remove(double x) {
        if (!std::isfinite(x)) {
            --st_.missing;
            return;
        }
        add(-x);
    }
    std::uint64_t s_;
    std::int64_t n_;
};

// ---------------------------------------------------------------- EMA / RMA (seeded recursion)
struct EmaState {
    bool seeded{false};
    std::int64_t count{0};
    double seed_sum{0};
    double value{0};
};
class EmaNode final : public StatefulNode<double, EmaState> {
public:
    EmaNode(std::uint64_t s, std::int64_t n, double alpha) : s_(s), n_(n), alpha_(alpha) { lookback = n; }
    void evaluate(Graph& g, std::int64_t i) override {
        const double x = g.typed<double>(s_)->col.raw(i);
        if (!st_.seeded) {
            if (!std::isfinite(x)) {
                st_.count = 0;
                st_.seed_sum = 0;
                col.set(i, {});
                return;
            }
            st_.seed_sum += x;
            if (++st_.count == n_) {
                st_.value = st_.seed_sum / static_cast<double>(n_);
                st_.seeded = true;
                col.set_raw(i, st_.value);
            } else {
                col.set(i, {});
            }
            return;
        }
        if (!std::isfinite(x)) {  // PauseAndEmitMissing
            col.set(i, {});
            return;
        }
        st_.value = alpha_ * x + (1.0 - alpha_) * st_.value;
        col.set_raw(i, st_.value);
    }

private:
    std::uint64_t s_;
    std::int64_t n_;
    double alpha_;
};

// ---------------------------------------------------------------- WMA
class WmaNode final : public TypedNode<double> {
public:
    WmaNode(std::uint64_t s, std::int64_t n) : s_(s), n_(n) { lookback = n; }
    void evaluate(Graph& g, std::int64_t i) override {
        if (i < n_ - 1) {
            col.set(i, {});
            return;
        }
        const auto& src = g.typed<double>(s_)->col;
        double num = 0;
        for (std::int64_t k = 0; k < n_; ++k) {
            const double x = src.raw(i - n_ + 1 + k);
            if (!std::isfinite(x)) {
                col.set(i, {});
                return;
            }
            num += x * static_cast<double>(k + 1);
        }
        col.set_raw(i, num / (static_cast<double>(n_) * static_cast<double>(n_ + 1) / 2.0));
    }

private:
    std::uint64_t s_;
    std::int64_t n_;
};

// ---------------------------------------------------------------- STDEV (population)
class StdevNode final : public TypedNode<double> {
public:
    StdevNode(std::uint64_t s, std::int64_t n) : s_(s), n_(n) { lookback = n; }
    void evaluate(Graph& g, std::int64_t i) override {
        if (i < n_ - 1) {
            col.set(i, {});
            return;
        }
        const auto& src = g.typed<double>(s_)->col;
        double sum = 0;
        for (std::int64_t j = i - n_ + 1; j <= i; ++j) {
            const double x = src.raw(j);
            if (!std::isfinite(x)) {
                col.set(i, {});
                return;
            }
            sum += x;
        }
        const double mean = sum / static_cast<double>(n_);
        double ss = 0;
        for (std::int64_t j = i - n_ + 1; j <= i; ++j) {
            const double d = src.raw(j) - mean;
            ss += d * d;
        }
        col.set_raw(i, std::sqrt(ss / static_cast<double>(n_)));
    }

private:
    std::uint64_t s_;
    std::int64_t n_;
};

// ---------------------------------------------------------------- highest / lowest (skip missing)
class ExtremeNode final : public TypedNode<double> {
public:
    ExtremeNode(std::uint64_t s, std::int64_t n, bool hi) : s_(s), n_(n), hi_(hi) { lookback = n; }
    void evaluate(Graph& g, std::int64_t i) override {
        if (i < n_ - 1) {
            col.set(i, {});
            return;
        }
        const auto& src = g.typed<double>(s_)->col;
        double best = kNaN;
        for (std::int64_t j = i - n_ + 1; j <= i; ++j) {
            const double x = src.raw(j);
            if (!std::isfinite(x)) continue;
            if (!std::isfinite(best) || (hi_ ? x > best : x < best)) best = x;
        }
        col.set_raw(i, best);
    }

private:
    std::uint64_t s_;
    std::int64_t n_;
    bool hi_;
};

// ---------------------------------------------------------------- true range
class TrueRangeNode final : public TypedNode<double> {
public:
    TrueRangeNode(std::uint64_t h, std::uint64_t l, std::uint64_t c) : h_(h), l_(l), c_(c) { lookback = 1; }
    void evaluate(Graph& g, std::int64_t i) override {
        const double h = g.typed<double>(h_)->col.raw(i);
        const double l = g.typed<double>(l_)->col.raw(i);
        if (!std::isfinite(h) || !std::isfinite(l)) {
            col.set(i, {});
            return;
        }
        if (i == 0) {
            col.set_raw(i, h - l);
            return;
        }
        const double pc = g.typed<double>(c_)->col.raw(i - 1);
        if (!std::isfinite(pc)) {
            col.set(i, {});
            return;
        }
        col.set_raw(i, std::max({h - l, std::fabs(h - pc), std::fabs(l - pc)}));
    }

private:
    std::uint64_t h_, l_, c_;
};

// ---------------------------------------------------------------- RSI
struct RsiState {
    bool seeded{false};
    std::int64_t count{0};
    double sum_gain{0}, sum_loss{0};
    double avg_gain{0}, avg_loss{0};
};
class RsiNode final : public StatefulNode<double, RsiState> {
public:
    RsiNode(std::uint64_t s, std::int64_t n, ta::RsiZeroPolicy p) : s_(s), n_(n), policy_(p) { lookback = n + 1; }
    void evaluate(Graph& g, std::int64_t i) override {
        const auto& src = g.typed<double>(s_)->col;
        const double x = src.raw(i);
        const double px = src.raw(i - 1);
        if (!std::isfinite(x) || !std::isfinite(px)) {
            if (!st_.seeded) {
                st_.count = 0;
                st_.sum_gain = st_.sum_loss = 0;
            }
            col.set(i, {});
            return;
        }
        const double ch = x - px;
        const double gain = ch > 0 ? ch : 0.0;
        const double loss = ch < 0 ? -ch : 0.0;
        if (!st_.seeded) {
            st_.sum_gain += gain;
            st_.sum_loss += loss;
            if (++st_.count < n_) {
                col.set(i, {});
                return;
            }
            st_.avg_gain = st_.sum_gain / static_cast<double>(n_);
            st_.avg_loss = st_.sum_loss / static_cast<double>(n_);
            st_.seeded = true;
        } else {
            const double a = 1.0 / static_cast<double>(n_);
            st_.avg_gain = a * gain + (1.0 - a) * st_.avg_gain;
            st_.avg_loss = a * loss + (1.0 - a) * st_.avg_loss;
        }
        col.set_raw(i, value());
    }

private:
    double value() const {
        if (st_.avg_loss == 0.0) {
            if (st_.avg_gain == 0.0 && policy_ == ta::RsiZeroPolicy::Neutral) return 50.0;
            return 100.0;
        }
        if (st_.avg_gain == 0.0) return 0.0;
        const double rs = st_.avg_gain / st_.avg_loss;
        return 100.0 - 100.0 / (1.0 + rs);
    }
    std::uint64_t s_;
    std::int64_t n_;
    ta::RsiZeroPolicy policy_;
};

// ---------------------------------------------------------------- VWAP (bool reset)
struct VwapState {
    double pv{0}, v{0};
};
class VwapNode final : public StatefulNode<double, VwapState> {
public:
    VwapNode(std::uint64_t s, std::uint64_t vol, std::uint64_t reset) : s_(s), vol_(vol), reset_(reset) {}
    void evaluate(Graph& g, std::int64_t i) override {
        if (g.typed<bool>(reset_)->get(i).is_true()) st_ = VwapState{};
        const double x = g.typed<double>(s_)->col.raw(i);
        const double v = g.typed<double>(vol_)->col.raw(i);
        if (std::isfinite(x) && std::isfinite(v)) {
            st_.pv += x * v;
            st_.v += v;
        }
        if (st_.v > 0) col.set_raw(i, st_.pv / st_.v);
        else col.set(i, {});
    }

private:
    std::uint64_t s_, vol_, reset_;
};

// ---------------------------------------------------------------- session-anchored VWAP
struct SessionVwapState {
    Timestamp seg_start{std::numeric_limits<Timestamp>::min()};
    Timestamp seg_end{std::numeric_limits<Timestamp>::min()};
    double pv{0}, pv2{0}, v{0};
};
class SessionVwapNode final : public StatefulNode<double, SessionVwapState> {
public:
    SessionVwapNode(std::uint64_t s, std::uint64_t vol, std::uint64_t time, time::SessionCalendar cal, bool stdev_mode)
        : s_(s), vol_(vol), time_(time), cal_(std::move(cal)), stdev_(stdev_mode) {}
    void evaluate(Graph& g, std::int64_t i) override {
        const auto tv = g.typed<std::int64_t>(time_)->get(i);
        if (!tv.has_value()) {
            col.set(i, {});
            return;
        }
        const Timestamp t = tv.value();
        if (!(t >= st_.seg_start && t < st_.seg_end)) {
            const auto inst = cal_.instance_at(t);
            if (!inst) {
                col.set(i, {});
                return;
            }
            if (inst->start != st_.seg_start) {
                st_ = SessionVwapState{};
                st_.seg_start = inst->start;
                st_.seg_end = inst->end;
            }
        }
        const double x = g.typed<double>(s_)->col.raw(i);
        const double v = g.typed<double>(vol_)->col.raw(i);
        if (std::isfinite(x) && std::isfinite(v)) {
            st_.pv += x * v;
            st_.pv2 += x * x * v;
            st_.v += v;
        }
        if (!(st_.v > 0)) {
            col.set(i, {});
            return;
        }
        const double vw = st_.pv / st_.v;
        if (!stdev_) {
            col.set_raw(i, vw);
            return;
        }
        const double var = std::max(0.0, st_.pv2 / st_.v - vw * vw);
        col.set_raw(i, std::sqrt(var));
    }

private:
    std::uint64_t s_, vol_, time_;
    time::SessionCalendar cal_;
    bool stdev_;
};

// ---------------------------------------------------------------- signals
class CrossNode final : public TypedNode<bool> {
public:
    CrossNode(std::uint64_t a, std::uint64_t b, int dir) : a_(a), b_(b), dir_(dir) { lookback = 1; }
    void evaluate(Graph& g, std::int64_t i) override {
        const auto& a = g.typed<double>(a_)->col;
        const auto& b = g.typed<double>(b_)->col;
        const double a0 = a.raw(i), b0 = b.raw(i), a1 = a.raw(i - 1), b1 = b.raw(i - 1);
        if (!std::isfinite(a0) || !std::isfinite(b0) || !std::isfinite(a1) || !std::isfinite(b1)) {
            col.set(i, {});
            return;
        }
        const bool up = a0 > b0 && a1 <= b1;
        const bool down = a0 < b0 && a1 >= b1;
        col.set(i, Value<bool>::of(dir_ > 0 ? up : dir_ < 0 ? down : (up || down)));
    }

private:
    std::uint64_t a_, b_;
    int dir_;
};

class RiseFallNode final : public TypedNode<bool> {
public:
    RiseFallNode(std::uint64_t s, std::int64_t n, bool rising) : s_(s), n_(n), rising_(rising) { lookback = n; }
    void evaluate(Graph& g, std::int64_t i) override {
        const auto& s = g.typed<double>(s_)->col;
        const double x = s.raw(i), p = s.raw(i - n_);
        if (!std::isfinite(x) || !std::isfinite(p)) {
            col.set(i, {});
            return;
        }
        col.set(i, Value<bool>::of(rising_ ? x > p : x < p));
    }

private:
    std::uint64_t s_;
    std::int64_t n_;
    bool rising_;
};

class EdgeNode final : public TypedNode<bool> {
public:
    explicit EdgeNode(std::uint64_t c) : c_(c) { lookback = 1; }
    void evaluate(Graph& g, std::int64_t i) override {
        const auto cur = g.typed<bool>(c_)->get(i);
        const auto prev = g.typed<bool>(c_)->get(i - 1);
        if (!cur.has_value() || !prev.has_value()) {
            col.set(i, {});
            return;
        }
        col.set(i, Value<bool>::of(cur.value() && !prev.value()));
    }

private:
    std::uint64_t c_;
};

std::uint64_t time_source_of(Graph* g) {
    // The runtime creates the market sources first; the time source is registered under "src:time".
    auto it = g->interned.find("src:time");
    return it == g->interned.end() ? 0 : it->second;
}

}  // namespace

namespace ta {

Result<Series<double>> sma(const Series<double>& source, std::int64_t length) {
    TRADING_TRY(check_series(source, "sma"));
    TRADING_TRY(check_length(length, "sma"));
    return add_node(source.graph(), std::make_unique<SmaNode>(source.raw_id(), length), {source.raw_id()},
                    k("sma", {source.raw_id()}, {std::to_string(length)}));
}

Result<Series<double>> ema(const Series<double>& source, std::int64_t length) {
    TRADING_TRY(check_series(source, "ema"));
    TRADING_TRY(check_length(length, "ema"));
    return add_node(source.graph(),
                    std::make_unique<EmaNode>(source.raw_id(), length, 2.0 / (static_cast<double>(length) + 1.0)),
                    {source.raw_id()}, k("ema", {source.raw_id()}, {std::to_string(length)}));
}

Result<Series<double>> rma(const Series<double>& source, std::int64_t length) {
    TRADING_TRY(check_series(source, "rma"));
    TRADING_TRY(check_length(length, "rma"));
    return add_node(source.graph(), std::make_unique<EmaNode>(source.raw_id(), length, 1.0 / static_cast<double>(length)),
                    {source.raw_id()}, k("rma", {source.raw_id()}, {std::to_string(length)}));
}

Result<Series<double>> wma(const Series<double>& source, std::int64_t length) {
    TRADING_TRY(check_series(source, "wma"));
    TRADING_TRY(check_length(length, "wma"));
    return add_node(source.graph(), std::make_unique<WmaNode>(source.raw_id(), length), {source.raw_id()},
                    k("wma", {source.raw_id()}, {std::to_string(length)}));
}

Result<Series<double>> vwma(const Series<double>& source, const Series<double>& volume, std::int64_t length) {
    TRADING_TRY(check_series(source, "vwma"));
    TRADING_TRY(check_series(volume, "vwma"));
    TRADING_TRY(check_length(length, "vwma"));
    TRADING_TRY_ASSIGN(num, sma(source * volume, length));
    TRADING_TRY_ASSIGN(den, sma(volume, length));
    return num / den;
}

Result<Series<double>> stdev(const Series<double>& source, std::int64_t length) {
    TRADING_TRY(check_series(source, "stdev"));
    TRADING_TRY(check_length(length, "stdev"));
    return add_node(source.graph(), std::make_unique<StdevNode>(source.raw_id(), length), {source.raw_id()},
                    k("stdev", {source.raw_id()}, {std::to_string(length)}));
}

Result<Series<double>> highest(const Series<double>& source, std::int64_t length) {
    TRADING_TRY(check_series(source, "highest"));
    TRADING_TRY(check_length(length, "highest"));
    return add_node(source.graph(), std::make_unique<ExtremeNode>(source.raw_id(), length, true), {source.raw_id()},
                    k("highest", {source.raw_id()}, {std::to_string(length)}));
}

Result<Series<double>> lowest(const Series<double>& source, std::int64_t length) {
    TRADING_TRY(check_series(source, "lowest"));
    TRADING_TRY(check_length(length, "lowest"));
    return add_node(source.graph(), std::make_unique<ExtremeNode>(source.raw_id(), length, false), {source.raw_id()},
                    k("lowest", {source.raw_id()}, {std::to_string(length)}));
}

Series<double> true_range(const Series<double>& high, const Series<double>& low, const Series<double>& close) {
    Graph* g = high.graph();
    if (!g || g != low.graph() || g != close.graph()) {
        if (g) g->defer(Error(ErrorCode::InvalidArgument, "true_range: invalid series", "ta"));
        return {};
    }
    auto r = add_node(g, std::make_unique<TrueRangeNode>(high.raw_id(), low.raw_id(), close.raw_id()),
                      {high.raw_id(), low.raw_id(), close.raw_id()},
                      k("true_range", {high.raw_id(), low.raw_id(), close.raw_id()}));
    if (!r) {
        g->defer(r.error());
        return {};
    }
    return r.value();
}

Result<Series<double>> atr(const Series<double>& high, const Series<double>& low, const Series<double>& close,
                           std::int64_t length) {
    TRADING_TRY(check_length(length, "atr"));
    auto tr = true_range(high, low, close);
    if (!tr) return Error(ErrorCode::InvalidArgument, "atr: invalid series", "ta");
    return rma(tr, length);
}

Result<BandsResult> bbands(const Series<double>& source, std::int64_t length, double multiplier) {
    if (!std::isfinite(multiplier) || multiplier < 0)
        return Error(ErrorCode::InvalidArgument, "bbands: multiplier must be finite and >= 0", "ta");
    TRADING_TRY_ASSIGN(basis, sma(source, length));
    TRADING_TRY_ASSIGN(dev, stdev(source, length));
    auto width = dev * multiplier;
    return BandsResult{basis, basis + width, basis - width};
}

Result<Series<double>> rsi(const Series<double>& source, std::int64_t length, RsiZeroPolicy policy) {
    TRADING_TRY(check_series(source, "rsi"));
    TRADING_TRY(check_length(length, "rsi"));
    return add_node(source.graph(), std::make_unique<RsiNode>(source.raw_id(), length, policy), {source.raw_id()},
                    k("rsi", {source.raw_id()}, {std::to_string(length), std::to_string(int(policy))}));
}

Result<MacdResult> macd(const Series<double>& source, std::int64_t fast, std::int64_t slow, std::int64_t signal) {
    if (fast >= slow) return Error(ErrorCode::InvalidArgument, "macd: fast must be < slow", "ta");
    TRADING_TRY_ASSIGN(f, ema(source, fast));
    TRADING_TRY_ASSIGN(s, ema(source, slow));
    auto line = f - s;
    TRADING_TRY_ASSIGN(sig, ema(line, signal));
    return MacdResult{line, sig, line - sig};
}

Result<Series<double>> mom(const Series<double>& source, std::int64_t length) {
    TRADING_TRY(check_length(length, "mom"));
    return change(source, length);
}

Series<double> vwap(const Series<double>& source, const Series<double>& volume, const Series<bool>& reset) {
    Graph* g = source.graph();
    if (!g || g != volume.graph() || g != reset.graph()) {
        if (g) g->defer(Error(ErrorCode::InvalidArgument, "vwap: invalid series", "ta"));
        return {};
    }
    auto r = add_node(g, std::make_unique<VwapNode>(source.raw_id(), volume.raw_id(), reset.raw_id()),
                      {source.raw_id(), volume.raw_id(), reset.raw_id()},
                      k("vwap", {source.raw_id(), volume.raw_id(), reset.raw_id()}));
    if (!r) {
        g->defer(r.error());
        return {};
    }
    return r.value();
}

static Result<Series<double>> session_vwap_impl(const Series<double>& source, const Series<double>& volume,
                                                const SessionAnchor& anchor, bool stdev_mode) {
    TRADING_TRY(check_series(source, "session_vwap"));
    Graph* g = source.graph();
    if (g != volume.graph()) return Error(ErrorCode::InvalidArgument, "session_vwap: mixed graphs", "ta");
    if (!anchor.calendar.valid())
        return Error(ErrorCode::InvalidConfiguration, "session_vwap: the anchor has no session calendar", "ta");
    const auto tid = time_source_of(g);
    if (!tid) return Error(ErrorCode::InternalError, "session_vwap: runtime time source missing", "ta");
    const std::string key = k(stdev_mode ? "session_vwap_sd" : "session_vwap", {source.raw_id(), volume.raw_id()},
                              {anchor.calendar.spec().to_json().dump()});
    return add_node(g, std::make_unique<SessionVwapNode>(source.raw_id(), volume.raw_id(), tid, anchor.calendar, stdev_mode),
                    {source.raw_id(), volume.raw_id()}, key);
}

Result<Series<double>> session_vwap(const Series<double>& source, const Series<double>& volume,
                                    const SessionAnchor& anchor) {
    return session_vwap_impl(source, volume, anchor, false);
}

Result<VwapResult> session_vwap_bands(const Series<double>& source, const Series<double>& volume,
                                      const SessionAnchor& anchor) {
    TRADING_TRY_ASSIGN(v, session_vwap_impl(source, volume, anchor, false));
    TRADING_TRY_ASSIGN(sd, session_vwap_impl(source, volume, anchor, true));
    return VwapResult{v, sd};
}

}  // namespace ta

namespace signals {

static Series<bool> cross_impl(const Series<double>& a, const Series<double>& b, int dir) {
    Graph* g = a.graph();
    if (!g || g != b.graph()) {
        if (g) g->defer(Error(ErrorCode::InvalidArgument, "cross: invalid series", "signals"));
        return {};
    }
    auto n = std::make_unique<CrossNode>(a.raw_id(), b.raw_id(), dir);
    n->post = g->depends_late(a.raw_id()) || g->depends_late(b.raw_id());
    return {g, g->add(std::move(n), k("cross", {a.raw_id(), b.raw_id()}, {std::to_string(dir)}))};
}

Series<bool> cross_above(const Series<double>& a, const Series<double>& b) { return cross_impl(a, b, 1); }
Series<bool> cross_below(const Series<double>& a, const Series<double>& b) { return cross_impl(a, b, -1); }
Series<bool> cross(const Series<double>& a, const Series<double>& b) { return cross_impl(a, b, 0); }
Series<bool> cross_above(const Series<double>& a, double level) {
    if (!a) return {};
    return cross_impl(a, detail::constant<double>(a.graph(), level), 1);
}
Series<bool> cross_below(const Series<double>& a, double level) {
    if (!a) return {};
    return cross_impl(a, detail::constant<double>(a.graph(), level), -1);
}

static Result<Series<bool>> rise_fall(const Series<double>& s, std::int64_t bars, bool rising) {
    if (!s) return Error(ErrorCode::InvalidArgument, "null series", "signals");
    if (bars < 1 || bars > kMaxLength) return Error(ErrorCode::InvalidArgument, "bars out of range", "signals");
    Graph* g = s.graph();
    auto n = std::make_unique<RiseFallNode>(s.raw_id(), bars, rising);
    n->post = g->depends_late(s.raw_id());
    const auto id = g->add(std::move(n), k(rising ? "rising" : "falling", {s.raw_id()}, {std::to_string(bars)}));
    if (!id) return Error(ErrorCode::InvalidConfiguration, "graph is frozen", "signals");
    return Series<bool>(g, id);
}
Result<Series<bool>> rising(const Series<double>& s, std::int64_t bars) { return rise_fall(s, bars, true); }
Result<Series<bool>> falling(const Series<double>& s, std::int64_t bars) { return rise_fall(s, bars, false); }

Series<bool> edge_trigger(const Series<bool>& cond) {
    if (!cond.raw_id()) return {};
    Graph* g = cond.graph();
    auto n = std::make_unique<EdgeNode>(cond.raw_id());
    n->post = g->depends_late(cond.raw_id());
    return {g, g->add(std::move(n), k("edge", {cond.raw_id()}))};
}

}  // namespace signals
}  // namespace trading
