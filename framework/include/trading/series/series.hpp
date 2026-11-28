// SPDX-License-Identifier: Apache-2.0
// NTF series: typed series handles and the per-study expression graph (NTF spec §6).
//
// Implementation notes
// - Every node stores one value per bar (a column). Bar i is the current bar; bars < i are
//   committed history and are never rewritten by an unconfirmed update.
// - Rollback (NTF §7.4) uses a save-on-first-unconfirmed protocol: before the first unconfirmed
//   execution of a bar each stateful object saves its committed state; later executions of the
//   same bar restore it; a confirmed execution restores (if saved), runs, then commits. Historical
//   bars therefore never copy state.
// - Nodes are created in dependency order, so creation order is a valid topological order.
#pragma once

#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

#include "trading/core/color.hpp"
#include "trading/core/ids.hpp"
#include "trading/core/result.hpp"
#include "trading/core/value.hpp"

namespace trading {

class BarContext;

template <class T>
inline constexpr bool is_series_element_v = std::is_same_v<T, double> || std::is_same_v<T, std::int64_t> ||
                                            std::is_same_v<T, bool> || std::is_same_v<T, Color>;

namespace time {
class SessionCalendar;
}

namespace detail {

// ---------------------------------------------------------------- columns
template <class T>
class Column;

template <>
class Column<double> {
public:
    void resize(std::size_t n) { d_.resize(n, std::numeric_limits<double>::quiet_NaN()); }
    std::size_t size() const noexcept { return d_.size(); }
    Value<double> get(std::int64_t i) const {
        if (i < 0 || static_cast<std::size_t>(i) >= d_.size()) return {};
        return Value<double>::of(d_[static_cast<std::size_t>(i)]);
    }
    double raw(std::int64_t i) const noexcept {
        return (i < 0 || static_cast<std::size_t>(i) >= d_.size()) ? std::numeric_limits<double>::quiet_NaN()
                                                                   : d_[static_cast<std::size_t>(i)];
    }
    void set(std::int64_t i, const Value<double>& v) {
        d_[static_cast<std::size_t>(i)] = v.has_value() ? v.value() : std::numeric_limits<double>::quiet_NaN();
    }
    void set_raw(std::int64_t i, double v) {
        d_[static_cast<std::size_t>(i)] = std::isfinite(v) ? v : std::numeric_limits<double>::quiet_NaN();
    }
    const std::vector<double>& data() const noexcept { return d_; }

private:
    std::vector<double> d_;
};

template <>
class Column<bool> {
public:
    void resize(std::size_t n) { d_.resize(n, std::int8_t{-1}); }
    std::size_t size() const noexcept { return d_.size(); }
    Value<bool> get(std::int64_t i) const {
        if (i < 0 || static_cast<std::size_t>(i) >= d_.size()) return {};
        const auto v = d_[static_cast<std::size_t>(i)];
        return v < 0 ? Value<bool>{} : Value<bool>::of(v != 0);
    }
    void set(std::int64_t i, const Value<bool>& v) {
        d_[static_cast<std::size_t>(i)] = v.has_value() ? (v.value() ? 1 : 0) : -1;
    }

private:
    std::vector<std::int8_t> d_;
};

template <class T>
class OptColumn {
public:
    void resize(std::size_t n) {
        d_.resize(n, T{});
        ok_.resize(n, 0);
    }
    std::size_t size() const noexcept { return d_.size(); }
    Value<T> get(std::int64_t i) const {
        if (i < 0 || static_cast<std::size_t>(i) >= d_.size() || !ok_[static_cast<std::size_t>(i)]) return {};
        return Value<T>::of(d_[static_cast<std::size_t>(i)]);
    }
    void set(std::int64_t i, const Value<T>& v) {
        const auto k = static_cast<std::size_t>(i);
        ok_[k] = v.has_value() ? 1 : 0;
        if (v.has_value()) d_[k] = v.value();
    }

private:
    std::vector<T> d_;
    std::vector<std::uint8_t> ok_;
};

template <>
class Column<std::int64_t> : public OptColumn<std::int64_t> {};
template <>
class Column<Color> : public OptColumn<Color> {};

// ---------------------------------------------------------------- nodes
class Graph;

class NodeBase {
public:
    virtual ~NodeBase() = default;
    std::uint64_t id{0};
    bool post{false};      // depends on a computed series: evaluated after on_bar()
    bool computed{false};  // values set by study code (NTF §6.7)
    bool source{false};    // market source, set by the runtime
    std::int64_t lookback{0};

    virtual void resize(std::size_t n) = 0;
    virtual void evaluate(Graph&, std::int64_t) {}
    virtual void clear_at(std::int64_t) {}
    // Rollback protocol (see file comment).
    virtual void save_or_restore() {}
    virtual void restore_if_saved() {}
    virtual void commit() {}
    virtual void reset_state() {}
};

template <class T>
class TypedNode : public NodeBase {
public:
    Column<T> col;
    void resize(std::size_t n) override { col.resize(n); }
    Value<T> get(std::int64_t i) const { return col.get(i); }
    void clear_at(std::int64_t i) override { col.set(i, Value<T>{}); }
};

template <class T, class S>
class StatefulNode : public TypedNode<T> {
public:
    void save_or_restore() override {
        if (!has_saved_) {
            saved_ = st_;
            has_saved_ = true;
        } else {
            st_ = saved_;
        }
    }
    void restore_if_saved() override {
        if (has_saved_) st_ = saved_;
    }
    void commit() override { has_saved_ = false; }
    void reset_state() override {
        st_ = S{};
        has_saved_ = false;
    }

protected:
    S st_{};

private:
    S saved_{};
    bool has_saved_{false};
};

// Per-study environment the runtime exposes to session-aware nodes.
struct GraphEnv {
    std::vector<Timestamp>* time_open{nullptr};
    std::vector<Timestamp>* time_close{nullptr};
};

class Graph {
public:
    std::vector<std::unique_ptr<NodeBase>> nodes;  // node id = index + 1
    std::unordered_map<std::string, std::uint64_t> interned;
    bool frozen{false};
    bool in_callback{false};
    std::optional<Error> deferred;
    std::int64_t current{-1};
    std::size_t size{0};
    std::uint64_t diag_division_by_zero{0};
    std::uint64_t diag_overflow{0};
    std::uint64_t diag_post_read{0};
    GraphEnv env;

    NodeBase* node(std::uint64_t id) const noexcept {
        return (id != 0 && id <= nodes.size()) ? nodes[id - 1].get() : nullptr;
    }
    template <class T>
    TypedNode<T>* typed(std::uint64_t id) const noexcept {
        return static_cast<TypedNode<T>*>(nodes[id - 1].get());
    }
    void defer(Error e) {
        if (!deferred) deferred = std::move(e);
    }
    bool depends_late(std::uint64_t id) const noexcept {
        const auto* n = node(id);
        return n != nullptr && (n->post || n->computed);
    }

    // Adds a node unless an identical interned node exists. Returns its id, or 0 when the graph
    // is frozen (a deferred error is recorded).
    template <class N>
    std::uint64_t add(std::unique_ptr<N> n, const std::string& intern_key = {}) {
        if (frozen) {
            defer(Error(ErrorCode::InvalidConfiguration, "series graph is frozen: nodes may only be created in define()",
                        "series"));
            return 0;
        }
        if (!intern_key.empty()) {
            auto it = interned.find(intern_key);
            if (it != interned.end()) return it->second;
        }
        n->id = nodes.size() + 1;
        n->resize(size);
        const auto id = n->id;
        nodes.push_back(std::move(n));
        if (!intern_key.empty()) interned.emplace(intern_key, id);
        return id;
    }
};

std::string param_key(double v);  // exact bit pattern, -0.0 normalised
std::string param_key(std::int64_t v);

}  // namespace detail

// ---------------------------------------------------------------- Series
template <class T>
class Series {
    static_assert(is_series_element_v<T>,
                  "Series<T> supports only double, std::int64_t, bool and trading::Color");

public:
    using element_type = T;
    Series() noexcept = default;
    Series(detail::Graph* g, std::uint64_t id) noexcept : g_(id ? g : nullptr), id_(g ? id : 0) {}

    Value<T> current(const BarContext&) const { return value_at_offset(0); }
    Result<Value<T>> at(const BarContext&, std::int64_t bars_ago) const { return checked_at(bars_ago); }

    SeriesId id() const noexcept { return SeriesId(id_); }
    explicit operator bool() const noexcept { return g_ != nullptr && id_ != 0; }

    // Implementation access (used by library code; not part of the documented user API).
    detail::Graph* graph() const noexcept { return g_; }
    std::uint64_t raw_id() const noexcept { return id_; }
    detail::TypedNode<T>* node() const noexcept { return g_ ? g_->template typed<T>(id_) : nullptr; }

    Value<T> value_at_offset(std::int64_t bars_ago) const {
        if (!g_ || id_ == 0 || bars_ago < 0) return {};
        if (bars_ago == 0 && g_->in_callback && g_->depends_late(id_)) {
            ++g_->diag_post_read;
            return {};
        }
        return g_->template typed<T>(id_)->get(g_->current - bars_ago);
    }
    Result<Value<T>> checked_at(std::int64_t bars_ago) const {
        if (!g_ || id_ == 0) return Error(ErrorCode::InvalidArgument, "null series handle", "series");
        if (bars_ago < 0) return Error(ErrorCode::InvalidArgument, "negative bars_ago", "series");
        if (bars_ago == 0 && g_->in_callback && g_->depends_late(id_))
            return Error(ErrorCode::InvalidArgument,
                         "current value of a computed or post-callback series is not available inside on_bar()",
                         "series");
        return g_->template typed<T>(id_)->get(g_->current - bars_ago);
    }

private:
    detail::Graph* g_{nullptr};
    std::uint64_t id_{0};
};

template <class T>
class ComputedSeries : public Series<T> {
public:
    ComputedSeries() noexcept = default;
    ComputedSeries(detail::Graph* g, std::uint64_t id) noexcept : Series<T>(g, id) {}
};

}  // namespace trading
