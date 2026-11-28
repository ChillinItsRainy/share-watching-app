// SPDX-License-Identifier: Apache-2.0
// NTF series: expression operators and helpers (NTF spec §6.3).
#pragma once

#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <string>
#include <utility>

#include "trading/series/series.hpp"

namespace trading {
namespace detail {

template <class R, class A, class F>
class UnaryNode final : public TypedNode<R> {
public:
    UnaryNode(std::uint64_t a, F f) : a_(a), f_(std::move(f)) {}
    void evaluate(Graph& g, std::int64_t i) override { this->col.set(i, f_(g.typed<A>(a_)->get(i))); }

private:
    std::uint64_t a_;
    F f_;
};

template <class R, class A, class B, class F>
class BinaryNode final : public TypedNode<R> {
public:
    BinaryNode(std::uint64_t a, std::uint64_t b, F f) : a_(a), b_(b), f_(std::move(f)) {}
    void evaluate(Graph& g, std::int64_t i) override {
        this->col.set(i, f_(g, g.typed<A>(a_)->get(i), g.typed<B>(b_)->get(i)));
    }

private:
    std::uint64_t a_, b_;
    F f_;
};

template <class R, class A, class B, class C, class F>
class TernaryNode final : public TypedNode<R> {
public:
    TernaryNode(std::uint64_t a, std::uint64_t b, std::uint64_t c, F f) : a_(a), b_(b), c_(c), f_(std::move(f)) {}
    void evaluate(Graph& g, std::int64_t i) override {
        this->col.set(i, f_(g.typed<A>(a_)->get(i), g.typed<B>(b_)->get(i), g.typed<C>(c_)->get(i)));
    }

private:
    std::uint64_t a_, b_, c_;
    F f_;
};

// Node reading its source's history (offset access): f(graph, source_id, i).
template <class R, class F>
class WindowNode final : public TypedNode<R> {
public:
    WindowNode(F f) : f_(std::move(f)) {}
    void evaluate(Graph& g, std::int64_t i) override { this->col.set(i, f_(g, i)); }

private:
    F f_;
};

template <class R, class A, class F>
Series<R> make_unary(const Series<A>& a, const std::string& key, F f) {
    Graph* g = a.graph();
    if (!g) return {};
    auto n = std::make_unique<UnaryNode<R, A, F>>(a.raw_id(), std::move(f));
    n->post = g->depends_late(a.raw_id());
    return Series<R>(g, g->add(std::move(n), key.empty() ? key : key + "#" + std::to_string(a.raw_id())));
}

template <class R, class A, class B, class F>
Series<R> make_binary(const Series<A>& a, const Series<B>& b, const std::string& key, F f) {
    Graph* g = a.graph();
    if (!g || !b.graph()) {
        if (g) g->defer(Error(ErrorCode::InvalidArgument, "null series operand", "series"));
        if (b.graph()) b.graph()->defer(Error(ErrorCode::InvalidArgument, "null series operand", "series"));
        return {};
    }
    if (g != b.graph()) {
        g->defer(Error(ErrorCode::InvalidArgument, "series from different graphs cannot be combined", "series"));
        return {};
    }
    auto n = std::make_unique<BinaryNode<R, A, B, F>>(a.raw_id(), b.raw_id(), std::move(f));
    n->post = g->depends_late(a.raw_id()) || g->depends_late(b.raw_id());
    const std::string k =
        key.empty() ? key : key + "#" + std::to_string(a.raw_id()) + "#" + std::to_string(b.raw_id());
    return Series<R>(g, g->add(std::move(n), k));
}

template <class R, class A, class B, class C, class F>
Series<R> make_ternary(const Series<A>& a, const Series<B>& b, const Series<C>& c, const std::string& key, F f) {
    Graph* g = a.graph();
    if (!g || g != b.graph() || g != c.graph()) {
        if (g) g->defer(Error(ErrorCode::InvalidArgument, "invalid or mixed-graph series operands", "series"));
        return {};
    }
    auto n = std::make_unique<TernaryNode<R, A, B, C, F>>(a.raw_id(), b.raw_id(), c.raw_id(), std::move(f));
    n->post = g->depends_late(a.raw_id()) || g->depends_late(b.raw_id()) || g->depends_late(c.raw_id());
    const std::string k = key.empty() ? key
                                      : key + "#" + std::to_string(a.raw_id()) + "#" + std::to_string(b.raw_id()) +
                                            "#" + std::to_string(c.raw_id());
    return Series<R>(g, g->add(std::move(n), k));
}

// A constant series in graph g.
template <class T>
Series<T> constant(Graph* g, T v);

template <>
Series<double> constant<double>(Graph* g, double v);
template <>
Series<std::int64_t> constant<std::int64_t>(Graph* g, std::int64_t v);
template <>
Series<bool> constant<bool>(Graph* g, bool v);
template <>
Series<Color> constant<Color>(Graph* g, Color v);

inline Value<double> finite_or_missing(double v) { return Value<double>::of(v); }

bool checked_add(std::int64_t a, std::int64_t b, std::int64_t& out) noexcept;
bool checked_sub(std::int64_t a, std::int64_t b, std::int64_t& out) noexcept;
bool checked_mul(std::int64_t a, std::int64_t b, std::int64_t& out) noexcept;

}  // namespace detail

// ---------------------------------------------------------------- arithmetic (double)
Series<double> operator+(const Series<double>& a, const Series<double>& b);
Series<double> operator-(const Series<double>& a, const Series<double>& b);
Series<double> operator*(const Series<double>& a, const Series<double>& b);
Series<double> operator/(const Series<double>& a, const Series<double>& b);
Series<double> operator%(const Series<double>& a, const Series<double>& b);
Series<double> operator+(const Series<double>& a, double b);
Series<double> operator-(const Series<double>& a, double b);
Series<double> operator*(const Series<double>& a, double b);
Series<double> operator/(const Series<double>& a, double b);
Series<double> operator+(double a, const Series<double>& b);
Series<double> operator-(double a, const Series<double>& b);
Series<double> operator*(double a, const Series<double>& b);
Series<double> operator/(double a, const Series<double>& b);
Series<double> operator-(const Series<double>& a);
Series<double> operator+(const Series<double>& a);

// ---------------------------------------------------------------- arithmetic (int64, overflow-checked)
Series<std::int64_t> operator+(const Series<std::int64_t>& a, const Series<std::int64_t>& b);
Series<std::int64_t> operator-(const Series<std::int64_t>& a, const Series<std::int64_t>& b);
Series<std::int64_t> operator*(const Series<std::int64_t>& a, const Series<std::int64_t>& b);
Series<std::int64_t> operator/(const Series<std::int64_t>& a, const Series<std::int64_t>& b);
Series<std::int64_t> operator%(const Series<std::int64_t>& a, const Series<std::int64_t>& b);

// ---------------------------------------------------------------- comparisons
Series<bool> operator<(const Series<double>& a, const Series<double>& b);
Series<bool> operator<=(const Series<double>& a, const Series<double>& b);
Series<bool> operator>(const Series<double>& a, const Series<double>& b);
Series<bool> operator>=(const Series<double>& a, const Series<double>& b);
Series<bool> operator==(const Series<double>& a, const Series<double>& b);
Series<bool> operator!=(const Series<double>& a, const Series<double>& b);
Series<bool> operator<(const Series<double>& a, double b);
Series<bool> operator<=(const Series<double>& a, double b);
Series<bool> operator>(const Series<double>& a, double b);
Series<bool> operator>=(const Series<double>& a, double b);
Series<bool> operator==(const Series<double>& a, double b);
Series<bool> operator!=(const Series<double>& a, double b);

// ---------------------------------------------------------------- logic (three-valued)
Series<bool> operator&&(const Series<bool>& a, const Series<bool>& b);
Series<bool> operator||(const Series<bool>& a, const Series<bool>& b);
Series<bool> operator!(const Series<bool>& a);

// ---------------------------------------------------------------- helpers
Series<double> select(const Series<bool>& cond, const Series<double>& a, const Series<double>& b);
Series<double> select(const Series<bool>& cond, const Series<double>& a, double b);
Series<double> select(const Series<bool>& cond, double a, const Series<double>& b);
Series<double> select(const Series<bool>& cond, double a, double b);
Series<Color> select(const Series<bool>& cond, Color a, Color b);
Series<Color> select(const Series<bool>& cond, const Series<Color>& a, const Series<Color>& b);
Series<bool> select(const Series<bool>& cond, const Series<bool>& a, const Series<bool>& b);

Series<double> nz(const Series<double>& s, double replacement = 0.0);
Series<double> nz(const Series<double>& s, const Series<double>& replacement);
Series<double> to_double(const Series<std::int64_t>& s);
Series<double> abs(const Series<double>& s);
Series<double> max(const Series<double>& a, const Series<double>& b);
Series<double> min(const Series<double>& a, const Series<double>& b);
Series<bool> is_missing(const Series<double>& s);

Result<Series<double>> lag(const Series<double>& s, std::int64_t bars);
Result<Series<bool>> lag(const Series<bool>& s, std::int64_t bars);
Result<Series<double>> change(const Series<double>& s, std::int64_t bars = 1);
Result<Series<double>> roc(const Series<double>& s, std::int64_t bars = 1);
Series<std::int64_t> barssince(const Series<bool>& cond);
Result<Series<double>> value_when(const Series<bool>& cond, const Series<double>& source, std::int64_t occurrence = 0);
Series<double> cum(const Series<double>& s);  // cumulative sum; missing values are skipped

// Colour from a condition: up colour when cond true, down colour when false, missing when missing.
Series<Color> color_if(const Series<bool>& cond, Color when_true, Color when_false);

}  // namespace trading
