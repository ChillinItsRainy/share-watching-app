// SPDX-License-Identifier: Apache-2.0
// NTF runtime: state cells with Transient / Persistent / Intrabar categories (NTF spec §7.4).
#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <typeinfo>
#include <utility>
#include <vector>

#include "trading/core/result.hpp"

namespace trading {

enum class StateCategory : std::uint8_t { Transient, Persistent, Intrabar };
enum class IntrabarResetPolicy : std::uint8_t { CarryForward, ResetToInitial, ResetByCallback };

template <class T>
struct StateCell {
    std::uint64_t slot{0};  // 1-based index in the study's state store
    explicit operator bool() const noexcept { return slot != 0; }
};

namespace detail {

class CellBase {
public:
    virtual ~CellBase() = default;
    std::string key;
    StateCategory category{StateCategory::Persistent};
    const std::type_info* type{nullptr};
    virtual void begin_execution(bool new_bar, bool confirmed) = 0;
    virtual void commit() = 0;
    virtual void reset() = 0;
};

template <class T>
class Cell final : public CellBase {
public:
    T value{};
    T initial{};
    IntrabarResetPolicy policy{IntrabarResetPolicy::CarryForward};
    std::function<T(const T&)> reset_fn;

    void begin_execution(bool new_bar, bool confirmed) override {
        switch (category) {
            case StateCategory::Transient:
                value = initial;
                break;
            case StateCategory::Persistent:
                if (!confirmed) {
                    if (!has_saved_) {
                        saved_ = value;
                        has_saved_ = true;
                    } else {
                        value = saved_;
                    }
                } else if (has_saved_) {
                    value = saved_;
                }
                break;
            case StateCategory::Intrabar:
                if (new_bar && started_) {
                    if (policy == IntrabarResetPolicy::ResetToInitial) value = initial;
                    else if (policy == IntrabarResetPolicy::ResetByCallback && reset_fn) value = reset_fn(value);
                }
                started_ = true;
                break;
        }
    }
    void commit() override { has_saved_ = false; }
    void reset() override {
        value = initial;
        has_saved_ = false;
        started_ = false;
    }

private:
    T saved_{};
    bool has_saved_{false};
    bool started_{false};
};

}  // namespace detail

class StateStore {
public:
    template <class T>
    Result<StateCell<T>> declare(std::string key, T initial, StateCategory cat,
                                 IntrabarResetPolicy pol = IntrabarResetPolicy::CarryForward,
                                 std::function<T(const T&)> fn = {}) {
        if (key.empty()) return Error(ErrorCode::InvalidArgument, "state key must not be empty", "state");
        if (index_.count(key))
            return Error(ErrorCode::InvalidConfiguration, "duplicate state key '" + key + "'", "state");
        auto c = std::make_unique<detail::Cell<T>>();
        c->key = key;
        c->category = cat;
        c->type = &typeid(T);
        c->value = initial;
        c->initial = initial;
        c->policy = pol;
        c->reset_fn = std::move(fn);
        cells_.push_back(std::move(c));
        index_[key] = cells_.size();
        return StateCell<T>{cells_.size()};
    }
    template <class T>
    const T& get(const StateCell<T>& cell) const {
        return static_cast<const detail::Cell<T>*>(cells_.at(cell.slot - 1).get())->value;
    }
    template <class T>
    void set(const StateCell<T>& cell, T v) {
        static_cast<detail::Cell<T>*>(cells_.at(cell.slot - 1).get())->value = std::move(v);
    }
    // In-place mutable access; rollback semantics are the same as set().
    template <class T>
    T& modify(const StateCell<T>& cell) {
        return static_cast<detail::Cell<T>*>(cells_.at(cell.slot - 1).get())->value;
    }
    void begin_execution(bool new_bar, bool confirmed) {
        for (auto& c : cells_) c->begin_execution(new_bar, confirmed);
    }
    void commit() {
        for (auto& c : cells_) c->commit();
    }
    void reset() {
        for (auto& c : cells_) c->reset();
    }
    void clear() {
        cells_.clear();
        index_.clear();
    }

private:
    std::vector<std::unique_ptr<detail::CellBase>> cells_;
    std::map<std::string, std::size_t> index_;
};

}  // namespace trading
