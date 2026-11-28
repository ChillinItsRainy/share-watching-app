// SPDX-License-Identifier: Apache-2.0
// NTF core: strong IDs, timestamps and bar indices (NTF spec §4.3).
#pragma once

#include <chrono>
#include <compare>
#include <cstdint>
#include <functional>

namespace trading {

using Timestamp = std::int64_t;  // UTC Unix epoch milliseconds
using Duration = std::chrono::milliseconds;
using Price = double;

template <class Tag>
class StrongId {
public:
    constexpr StrongId() noexcept = default;
    constexpr explicit StrongId(std::uint64_t v) noexcept : v_(v) {}
    constexpr std::uint64_t value() const noexcept { return v_; }
    constexpr bool valid() const noexcept { return v_ != 0; }
    constexpr explicit operator bool() const noexcept { return v_ != 0; }
    friend constexpr auto operator<=>(const StrongId&, const StrongId&) = default;

private:
    std::uint64_t v_{0};
};

struct SeriesIdTag;
struct ObjectIdTag;
struct OrderIdTag;
struct TradeIdTag;
struct SymbolIdTag;
struct StudyIdTag;
struct EngineIdTag;
struct SubscriptionIdTag;
struct ContextIdTag;
struct UpdateIdTag;
struct PlotIdTag;
struct AlertIdTag;
struct PaneIdTag;

using SeriesId = StrongId<SeriesIdTag>;
using ObjectId = StrongId<ObjectIdTag>;
using OrderId = StrongId<OrderIdTag>;
using TradeId = StrongId<TradeIdTag>;
using SymbolId = StrongId<SymbolIdTag>;
using StudyId = StrongId<StudyIdTag>;
using EngineId = StrongId<EngineIdTag>;
using SubscriptionId = StrongId<SubscriptionIdTag>;
using ContextId = StrongId<ContextIdTag>;
using UpdateId = StrongId<UpdateIdTag>;
using PlotId = StrongId<PlotIdTag>;
using AlertId = StrongId<AlertIdTag>;

// Pane 0 is the main price pane, so PaneId is a plain value type (zero is valid).
struct PaneId {
    std::uint64_t value{0};
    friend constexpr auto operator<=>(const PaneId&, const PaneId&) = default;
};

class BarIndex {
public:
    constexpr BarIndex() noexcept = default;
    constexpr explicit BarIndex(std::uint64_t v) noexcept : v_(v) {}
    constexpr std::uint64_t value() const noexcept { return v_; }
    constexpr std::int64_t as_signed() const noexcept { return static_cast<std::int64_t>(v_); }
    friend constexpr auto operator<=>(const BarIndex&, const BarIndex&) = default;

private:
    std::uint64_t v_{0};
};

struct BarId {
    Timestamp time_open{0};
    friend constexpr auto operator<=>(const BarId&, const BarId&) = default;
};

}  // namespace trading

template <class Tag>
struct std::hash<trading::StrongId<Tag>> {
    std::size_t operator()(const trading::StrongId<Tag>& id) const noexcept {
        return std::hash<std::uint64_t>{}(id.value());
    }
};
