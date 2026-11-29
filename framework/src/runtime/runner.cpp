// SPDX-License-Identifier: Apache-2.0
// StudyRunner: bar-by-bar execution with rollback, output collection and history batching.
#include <cmath>
#include <cstdio>
#include <exception>
#include <limits>
#include <map>
#include <mutex>

#include "trading/runtime/runner.hpp"

namespace trading::runtime {

using detail::StudyCore;

namespace {

std::string format_number(double v, int precision) {
    if (!std::isfinite(v)) return "NaN";
    char buf[64];
    std::snprintf(buf, sizeof buf, "%.*f", precision < 0 ? 2 : precision, v);
    return buf;
}

std::string expand_template(const std::string& tpl, const StudyCore& c, std::int64_t index) {
    std::string out;
    out.reserve(tpl.size() + 16);
    for (std::size_t i = 0; i < tpl.size();) {
        if (tpl.compare(i, 4, "{{{{") == 0) {
            out += "{{";
            i += 4;
            continue;
        }
        if (tpl.compare(i, 2, "{{") == 0) {
            const auto e = tpl.find("}}", i);
            if (e != std::string::npos) {
                const std::string name = tpl.substr(i + 2, e - i - 2);
                const int prec = c.symbol.price_precision;
                if (name == "ticker") out += c.symbol.ticker.empty() ? c.context.symbol : c.symbol.ticker;
                else if (name == "exchange") out += c.symbol.exchange;
                else if (name == "interval") out += c.context.timeframe.to_string();
                else if (name == "time") out += time::format_iso_utc(c.bar.time_open);
                else if (name == "open") out += format_number(c.bar.open, prec);
                else if (name == "high") out += format_number(c.bar.high, prec);
                else if (name == "low") out += format_number(c.bar.low, prec);
                else if (name == "close") out += format_number(c.bar.close, prec);
                else if (name == "volume") out += c.bar.volume.has_value() ? format_number(c.bar.volume.value(), 0) : "NaN";
                else if (name.rfind("plot:", 0) == 0) {
                    const std::string title = name.substr(5);
                    std::string v = "NaN";
                    for (const auto& p : c.plots)
                        if (p.decl.title == title && p.value_series)
                            v = format_number(c.graph.typed<double>(p.value_series)->col.raw(index), prec);
                    out += v;
                }
                i = e + 2;
                continue;
            }
        }
        out += tpl[i++];
    }
    return out;
}

}  // namespace

Json descriptor_json(const StudyCore& c, std::string_view id, std::uint32_t version) {
    Json j;
    j["abi"] = 1;
    j["id"] = std::string(id);
    j["version"] = version;
    j["name"] = c.hints.default_name.empty() ? std::string(id) : c.hints.default_name;
    j["kind"] = c.kind == StudyKind::Indicator ? "indicator" : "strategy";
    if (c.indicator_profile) j["profile"] = "indicator";
    j["overlay"] = c.overlay;
    Json panes = Json::array();
    for (const auto& p : c.panes) {
        Json pj;
        pj["id"] = p.id.value;
        pj["name"] = p.name;
        if (p.fixed_min.has_value()) pj["min"] = p.fixed_min.value();
        if (p.fixed_max.has_value()) pj["max"] = p.fixed_max.value();
        if (p.precision >= 0) pj["precision"] = p.precision;
        panes.push_back(pj);
    }
    j["panes"] = panes;
    Json plots = Json::array(), levels = Json::array();
    for (const auto& b : c.plots) {
        const auto& p = b.decl;
        Json pj;
        pj["id"] = p.id.value();
        pj["title"] = p.title;
        pj["pane"] = p.pane.value;
        pj["color"] = chart::color_to_json(p.color);
        pj["line_width"] = p.line_width;
        if (p.is_level) {
            pj["level"] = p.level;
            pj["line_style"] = std::string(chart::to_string(p.line_style));
            levels.push_back(pj);
            continue;
        }
        pj["style"] = std::string(chart::to_string(p.style));
        pj["shape"] = std::string(chart::to_string(p.shape));
        pj["location"] = std::string(chart::to_string(p.location));
        if (!p.character.empty()) pj["character"] = p.character;
        if (!p.text.empty()) pj["text"] = p.text;
        pj["visible"] = p.visible;
        pj["histbase"] = p.histbase;
        pj["dynamic_color"] = p.dynamic_color;
        if (p.offset != 0) pj["offset"] = p.offset;  // absent = 0, so older hosts read it unchanged
        plots.push_back(pj);
    }
    j["plots"] = plots;
    j["levels"] = levels;
    Json fills = Json::array();
    for (const auto& f : c.fills) {
        Json fj;
        fj["id"] = f.id;
        fj["a"] = f.a.value();
        if (f.use_level) fj["level"] = f.level;
        else fj["b"] = f.b.value();
        fj["color"] = chart::color_to_json(f.color);
        if (!f.title.empty()) fj["title"] = f.title;
        fills.push_back(fj);
    }
    j["fills"] = fills;
    j["inputs"] = c.inputs.schema_json();
    Json alerts = Json::array();
    for (const auto& a : c.alert_conditions) {
        alerts.push_back({{"id", a.decl.id},
                          {"key", a.decl.key},
                          {"message", a.decl.message},
                          {"frequency", a.decl.frequency ? "once_per_bar" : "once_per_bar_close"}});
    }
    j["alert_conditions"] = alerts;
    j["bgcolor"] = !c.backgrounds.empty();
    j["host_hints"] = {{"default_name", c.hints.default_name},
                       {"icon", c.hints.icon},
                       {"category", c.hints.category},
                       {"requires_time_axis", c.hints.requires_time_axis},
                       {"requires_intraday", c.hints.requires_intraday}};
    j["input_event_types"] = Json::array({1, 2, 3});
    return j;
}

const time::TzDatabase* shared_tz_database(const std::string& directory) {
    static std::mutex m;
    static std::map<std::string, std::unique_ptr<time::TzDatabase>> dbs;
    if (directory.empty()) return nullptr;
    std::lock_guard<std::mutex> lock(m);
    auto& slot = dbs[directory];
    if (!slot) slot = std::make_unique<time::TzDatabase>(directory);
    return slot.get();
}

struct StudyRunner::Impl {
    std::unique_ptr<StudyCore> core;
    std::unique_ptr<IStudy> study;
    Json config;
    std::vector<detail::NodeBase*> pre_nodes, post_nodes, all_nodes;
    bool open_bar{false};           // the last bar slot is unconfirmed
    bool saved_since_commit{false};
    bool seen_realtime{false};
    bool failed{false};
    std::uint64_t output_sequence{0};
    std::uint64_t frame_revision{0};
    std::uint64_t alert_ids{1};
    std::map<std::uint64_t, std::uint64_t> host_versions;
    struct Batch {
        std::int64_t first{-1};
        std::vector<double> values;
        std::vector<std::uint32_t> colors;
        std::vector<std::uint8_t> present;
    };
    std::vector<Batch> batches;
    std::vector<chart::OutputEvent> pending;
    struct AlertState {
        std::int64_t last_fire{-1};
        std::int64_t fired_bar{-1};
        std::int64_t last_session{std::numeric_limits<std::int64_t>::min()};
    };
    std::vector<AlertState> alert_state;
    time::SessionCalendar session_calendar;
    std::optional<time::SessionInstance> current_session;
    std::uint64_t diagnostics_emitted{0};
};

StudyRunner::StudyRunner(StudyFactory factory, std::string study_id, std::uint32_t version)
    : impl_(std::make_unique<Impl>()), factory_(std::move(factory)), study_id_(std::move(study_id)), version_(version) {}

StudyRunner::~StudyRunner() = default;

std::int64_t StudyRunner::bar_count() const noexcept {
    return impl_->core ? static_cast<std::int64_t>(impl_->core->graph.size) : 0;
}

namespace {

Result<std::unique_ptr<StudyCore>> build_core(const StudyFactory& factory, std::unique_ptr<IStudy>& study,
                                              const Json& config, bool profile) {
    auto core = std::make_unique<StudyCore>();
    core->indicator_profile = profile;
    if (config.contains("symbol_info")) {
        TRADING_TRY_ASSIGN(si, data::SymbolInfo::from_json(config["symbol_info"]));
        core->symbol = si;
    }
    if (config.contains("context")) {
        TRADING_TRY_ASSIGN(ctx, data::DataContext::from_json(config["context"]));
        core->context = ctx;
    }
    if (config.contains("engine") && config["engine"].is_object())
        core->tzdb = shared_tz_database(config["engine"].value("tzdata_path", ""));
    core->init_sources();
    TRADING_TRY(core->inputs.set_overrides(config.value("inputs", Json::object())));
    try {
        study = factory();
    } catch (const std::exception& e) {
        return Error(ErrorCode::RuntimeFailure, std::string("study construction threw: ") + e.what(), "runtime");
    }
    if (!study) return Error(ErrorCode::InternalError, "study factory returned null", "runtime");
    StudyBuilder b(*core);
    core->defining = true;
    Result<void> r = Error(ErrorCode::InternalError, "define() did not run", "runtime");
    try {
        r = study->define(b);
    } catch (const std::exception& e) {
        r = Error(ErrorCode::RuntimeFailure, std::string("define() threw: ") + e.what(), "runtime");
    } catch (...) {
        r = Error(ErrorCode::RuntimeFailure, "define() threw a non-standard exception", "runtime");
    }
    core->defining = false;
    if (!r) return std::move(r).error();
    if (core->graph.deferred) return *core->graph.deferred;
    TRADING_TRY(core->inputs.finish());
    for (const auto& f : core->fills) {
        bool a = false, bb = f.use_level;
        for (const auto& p : core->plots) {
            a = a || p.decl.id == f.a;
            bb = bb || p.decl.id == f.b;
        }
        if (!a || !bb) return Error(ErrorCode::InvalidConfiguration, "fill refers to an unknown plot", "chart");
    }
    core->graph.frozen = true;
    core->graph.env.time_open = &core->time_open;
    core->graph.env.time_close = &core->time_close;
    return core;
}

}  // namespace

Result<void> StudyRunner::configure(const Json& config) {
    auto& im = *impl_;
    std::unique_ptr<IStudy> study;
    auto core = build_core(factory_, study, config, indicator_profile_);
    if (!core) {
        configured_ = false;
        return std::move(core).error();
    }
    im.core = std::move(core).value();
    im.study = std::move(study);
    im.config = config;
    im.pre_nodes.clear();
    im.post_nodes.clear();
    im.all_nodes.clear();
    for (auto& n : im.core->graph.nodes) {
        im.all_nodes.push_back(n.get());
        if (n->source || n->computed) continue;
        (n->post ? im.post_nodes : im.pre_nodes).push_back(n.get());
    }
    im.open_bar = false;
    im.saved_since_commit = false;
    im.seen_realtime = false;
    im.failed = false;
    im.host_versions.clear();
    im.batches.assign(im.core->plots.size(), {});
    im.pending.clear();
    im.alert_state.assign(im.core->alert_conditions.size(), {});
    im.current_session.reset();
    im.diagnostics_emitted = 0;
    auto cal = im.core->calendar(im.core->context.session);
    im.session_calendar = cal ? cal.value() : time::SessionCalendar();
    configured_ = true;
    return {};
}

Result<Json> StudyRunner::describe() {
    if (configured_) return descriptor_json(*impl_->core, study_id_, version_);
    std::unique_ptr<IStudy> study;
    TRADING_TRY_ASSIGN(core, build_core(factory_, study, Json::object(), indicator_profile_));
    return descriptor_json(*core, study_id_, version_);
}

Result<void> StudyRunner::reset(ResetReason reason) {
    if (reason == ResetReason::Reconfigure) {
        configured_ = false;
        impl_->core.reset();
        impl_->study.reset();
        return {};
    }
    if (!configured_) return Error(ErrorCode::InvalidConfiguration, "reset before configure", "runtime");
    if (impl_->study) {
        try {
            (void)impl_->study->on_reset(reason);
        } catch (...) {
        }
    }
    const Json cfg = impl_->config;
    return configure(cfg);
}

Result<void> StudyRunner::on_event(const InputEvent& ev, chart::OutputSink& sink) {
    if (!configured_) return Error(ErrorCode::InvalidConfiguration, "on_event before configure", "runtime");
    auto& im = *impl_;
    if (im.failed) return Error(ErrorCode::RuntimeFailure, "study has failed; reset or reconfigure it", "runtime");
    if (ev.type == InputEventType::Tick) return {};  // ticks do not trigger executions (NTF §7.1)
    if (ev.type != InputEventType::BarOpen && ev.type != InputEventType::BarUpdate && ev.type != InputEventType::BarClose)
        return Error(ErrorCode::UnsupportedFeature, "unknown input event type", "runtime");
    TRADING_TRY(ev.bar.validate());
    StudyCore& c = *im.core;
    const bool realtime = (ev.flags & kEventRealtime) != 0;
    const bool confirmed = ev.type == InputEventType::BarClose;

    auto emit = [&](chart::OutputEvent e) -> Result<void> {
        e.output_sequence = ++im.output_sequence;
        return sink.emit(e);
    };

    auto diag = [&](std::uint32_t sev, ErrorCode code, std::string msg, std::int64_t bar) -> Result<void> {
        if (im.diagnostics_emitted >= limits_.max_diagnostics) return {};
        ++im.diagnostics_emitted;
        chart::OutputEvent e;
        e.type = chart::OutputType::Diagnostic;
        e.bar_index = bar;
        chart::DiagnosticEvent d;
        d.severity = sev;
        d.code = static_cast<std::int32_t>(code);
        d.timestamp = ev.bar.time_open;
        d.bar_index = bar;
        d.component = "runtime";
        d.message = std::move(msg);
        e.payload = std::move(d);
        return emit(std::move(e));
    };

    // Emits drawing-object changes for every dirty id.
    auto emit_objects = [&]() -> Result<void> {
        for (const auto id : c.registry.dirty) {
            auto it = c.registry.live.find(id);
            auto hv = im.host_versions.find(id);
            if (it != c.registry.live.end()) {
                if (hv != im.host_versions.end() && hv->second == it->second.version) continue;
                const auto op = hv == im.host_versions.end() ? chart::ObjectOp::Create : chart::ObjectOp::Replace;
                chart::OutputEvent e;
                e.bar_index = c.graph.current;
                if (const auto* d = std::get_if<chart::DrawingObject>(&it->second.object)) {
                    e.type = chart::OutputType::Drawing;
                    e.payload = chart::DrawingEvent{op, *d};
                } else if (const auto* h = std::get_if<chart::PriceHistogram>(&it->second.object)) {
                    e.type = chart::OutputType::PriceHistogram;
                    e.payload = chart::HistogramEvent{op, *h};
                } else {
                    e.type = chart::OutputType::Table;
                    e.payload = chart::TableEvent{op, std::get<chart::Table>(it->second.object)};
                }
                TRADING_TRY(emit(std::move(e)));
                im.host_versions[id] = it->second.version;
            } else if (hv != im.host_versions.end()) {
                chart::OutputEvent e;
                e.bar_index = c.graph.current;
                // The kind of a deleted object is unknown here; hosts delete by id across kinds.
                e.type = chart::OutputType::Drawing;
                chart::DrawingObject o;
                o.id = ObjectId(id);
                e.payload = chart::DrawingEvent{chart::ObjectOp::Delete, o};
                TRADING_TRY(emit(std::move(e)));
                im.host_versions.erase(hv);
            }
        }
        c.registry.dirty.clear();
        return {};
    };

    auto flush_history = [&]() -> Result<void> {
        for (std::size_t k = 0; k < im.batches.size(); ++k) {
            auto& b = im.batches[k];
            if (b.values.empty()) continue;
            chart::OutputEvent e;
            e.type = chart::OutputType::PlotUpdate;
            e.flags = chart::kOutputCommitted;
            e.bar_index = b.first + static_cast<std::int64_t>(b.values.size()) - 1;
            chart::PlotUpdate u;
            u.plot = c.plots[k].decl.id;
            u.first_bar_index = b.first;
            u.values = std::move(b.values);
            if (c.plots[k].color_series) {
                u.colors = std::move(b.colors);
                u.color_present = std::move(b.present);
            }
            e.payload = std::move(u);
            TRADING_TRY(emit(std::move(e)));
            b = Impl::Batch{};
        }
        for (auto& e : im.pending) TRADING_TRY(emit(std::move(e)));
        im.pending.clear();
        return emit_objects();
    };

    if (realtime && !im.seen_realtime) {
        TRADING_TRY(flush_history());
    }

    // ---------------------------------------------------------------- place the event
    const std::int64_t n = static_cast<std::int64_t>(c.graph.size);
    const Timestamp last_open = n > 0 ? c.time_open[static_cast<std::size_t>(n - 1)] : std::numeric_limits<Timestamp>::min();
    std::int64_t index = n;
    bool new_bar = true;
    if (n > 0 && ev.bar.time_open == last_open) {
        if (!im.open_bar)
            return diag(3, ErrorCode::InvalidArgument, "update for an already committed bar rejected", n - 1);
        index = n - 1;
        new_bar = false;
    } else if (n > 0 && ev.bar.time_open < last_open) {
        return diag(3, ErrorCode::InvalidArgument, "out-of-order bar rejected", n - 1);
    }

    auto execute = [&](std::int64_t idx, bool is_new, bool is_confirmed, const data::Bar& bar, std::uint32_t flags,
                       bool is_rt) -> Result<void> {
        auto& g = c.graph;
        if (is_new) {
            g.size = static_cast<std::size_t>(idx + 1);
            for (auto* node : im.all_nodes) node->resize(g.size);
            c.time_open.push_back(bar.time_open);
            c.time_close.push_back(bar.time_close);
        } else {
            c.time_close[static_cast<std::size_t>(idx)] = bar.time_close;
        }
        g.current = idx;
        c.bar = bar;
        // Sources.
        auto setd = [&](std::uint64_t id, double v) { g.typed<double>(id)->col.set_raw(idx, v); };
        setd(c.src_open, bar.open);
        setd(c.src_high, bar.high);
        setd(c.src_low, bar.low);
        setd(c.src_close, bar.close);
        setd(c.src_volume, bar.volume.has_value() ? bar.volume.value() : std::nan(""));
        setd(c.src_hl2, (bar.high + bar.low) / 2.0);
        setd(c.src_hlc3, (bar.high + bar.low + bar.close) / 3.0);
        setd(c.src_ohlc4, (bar.open + bar.high + bar.low + bar.close) / 4.0);
        setd(c.src_hlcc4, (bar.high + bar.low + 2.0 * bar.close) / 4.0);
        g.typed<std::int64_t>(c.src_time)->col.set(idx, Value<std::int64_t>::of(bar.time_open));
        g.typed<std::int64_t>(c.src_time_close)->col.set(idx, Value<std::int64_t>::of(bar.time_close));
        // Rollback protocol.
        if (!is_confirmed) {
            for (auto* node : im.all_nodes) node->save_or_restore();
            im.saved_since_commit = true;
        } else if (im.saved_since_commit) {
            for (auto* node : im.all_nodes) node->restore_if_saved();
        }
        c.state.begin_execution(is_new, is_confirmed);
        c.registry.begin_execution(is_confirmed);
        for (auto* node : im.all_nodes)
            if (node->computed) node->clear_at(idx);
        // Bar state.
        BarState& bs = c.bar_state;
        bs = BarState{};
        bs.is_first_dataset_bar = idx == 0;
        bs.is_realtime = is_rt;
        bs.is_historical = !is_rt;
        bs.is_confirmed = is_confirmed;
        bs.is_new_bar = is_new;
        bs.is_missing = bar.missing;
        bs.is_last_confirmed_history = (flags & kEventLastHistoryBar) != 0;
        bs.is_latest_available_bar = is_rt || (flags & (kEventLastHistoryBar | kEventLastDatasetBar)) != 0;
        bs.is_first_realtime_bar = is_rt && !im.seen_realtime;
        if (!is_rt) bs.is_last_dataset_bar = Value<bool>::of((flags & kEventLastDatasetBar) != 0);
        if (im.session_calendar.valid()) {
            if (!im.current_session || !(bar.time_open >= im.current_session->start && bar.time_open < im.current_session->end))
                im.current_session = im.session_calendar.instance_at(bar.time_open);
            if (im.current_session) {
                bool first = true;
                if (idx > 0) {
                    const Timestamp prev = c.time_open[static_cast<std::size_t>(idx - 1)];
                    first = prev < im.current_session->start;
                }
                bs.is_session_first = Value<bool>::of(first);
                bs.is_session_last = Value<bool>::of(bar.time_close >= im.current_session->end);
            } else {
                bs.is_session_first = Value<bool>::of(false);
                bs.is_session_last = Value<bool>::of(false);
            }
        }
        // Evaluate.
        for (auto* node : im.pre_nodes) node->evaluate(g, idx);
        BarContext ctx(c);
        Result<void> r;
        g.in_callback = true;
        try {
            r = im.study->on_bar(ctx);
        } catch (const std::exception& e) {
            r = Error(ErrorCode::RuntimeFailure, std::string("on_bar() threw: ") + e.what(), "runtime");
        } catch (...) {
            r = Error(ErrorCode::RuntimeFailure, "on_bar() threw a non-standard exception", "runtime");
        }
        g.in_callback = false;
        if (!r) {
            const auto& err = r.error();
            if (err.severity == Severity::Error || err.severity == Severity::Critical) {
                im.failed = true;
                return r;
            }
            TRADING_TRY(diag(err.severity == Severity::Warning ? 3 : 2, err.code, err.message, idx));
        }
        if (g.deferred) {
            im.failed = true;
            return Error(ErrorCode::InvalidConfiguration, g.deferred->message, "series");
        }
        for (auto* node : im.post_nodes) node->evaluate(g, idx);

        // ------------------------------------------------------------ outputs
        const bool batch = !is_rt;
        for (std::size_t k = 0; k < c.plots.size(); ++k) {
            const auto& p = c.plots[k];
            if (!p.value_series) continue;
            const double v = g.typed<double>(p.value_series)->col.raw(idx);
            std::uint32_t col = 0;
            std::uint8_t present = 0;
            if (p.color_series) {
                const auto cv = g.typed<Color>(p.color_series)->get(idx);
                if (cv.has_value()) {
                    col = cv.value().packed();
                    present = 1;
                }
            }
            if (batch) {
                auto& b = im.batches[k];
                if (b.first < 0) b.first = idx;
                b.values.push_back(v);
                if (p.color_series) {
                    b.colors.push_back(col);
                    b.present.push_back(present);
                }
            } else {
                chart::OutputEvent e;
                e.type = chart::OutputType::PlotUpdate;
                e.flags = chart::kOutputFrameReplace | (is_confirmed ? chart::kOutputCommitted : chart::kOutputProvisional);
                e.frame_revision = ++im.frame_revision;
                e.bar_index = idx;
                chart::PlotUpdate u;
                u.plot = p.decl.id;
                u.first_bar_index = idx;
                u.values = {v};
                if (p.color_series) {
                    u.colors = {col};
                    u.color_present = {present};
                }
                e.payload = std::move(u);
                TRADING_TRY(emit(std::move(e)));
            }
        }
        for (const auto& bgb : c.backgrounds) {
            const auto cv = g.typed<Color>(bgb.color_series)->get(idx);
            if (!cv.has_value() && batch) continue;
            chart::OutputEvent e;
            e.type = chart::OutputType::BarStyle;
            e.bar_index = idx;
            e.flags = is_confirmed ? chart::kOutputCommitted : chart::kOutputProvisional;
            chart::BarStyleEvent bse;
            bse.bar_index = idx;
            bse.flags = cv.has_value() ? (1u << 3) : 0u;
            bse.background_rgba = cv.has_value() ? cv.value().packed() : 0u;
            e.payload = bse;
            if (batch) im.pending.push_back(std::move(e));
            else TRADING_TRY(emit(std::move(e)));
        }
        // Alert conditions.
        for (std::size_t k = 0; k < c.alert_conditions.size(); ++k) {
            const auto& a = c.alert_conditions[k];
            auto& st = im.alert_state[k];
            const bool cond = g.typed<bool>(a.series)->get(idx).is_true();
            if (!cond) continue;
            const bool once_per_bar = a.options.frequency == AlertFrequency::OncePerBar;
            if (!once_per_bar && !is_confirmed) continue;
            if (once_per_bar && st.fired_bar == idx) continue;
            if (a.options.cooldown_bars > 0 && st.last_fire >= 0 &&
                idx - st.last_fire <= static_cast<std::int64_t>(a.options.cooldown_bars))
                continue;
            std::int64_t session_key = std::numeric_limits<std::int64_t>::min();
            if (a.options.once_per_session && im.current_session) {
                session_key = im.current_session->start;
                if (st.last_session == session_key) continue;
            }
            st.fired_bar = idx;
            st.last_fire = idx;
            if (a.options.once_per_session) st.last_session = session_key;
            chart::OutputEvent e;
            e.type = chart::OutputType::Alert;
            e.bar_index = idx;
            e.flags = is_confirmed ? chart::kOutputCommitted : (chart::kOutputProvisional | chart::kOutputIntrabarAlert);
            chart::AlertEvent ae;
            ae.alert_id = im.alert_ids++;
            ae.key = a.decl.key;
            ae.message = expand_template(a.decl.message, c, idx);
            ae.timestamp = bar.time_open;
            ae.bar_index = idx;
            ae.severity = a.options.severity == AlertSeverity::Critical ? 5u
                          : a.options.severity == AlertSeverity::Warning ? 3u
                                                                         : 2u;
            ae.intrabar = !is_confirmed;
            e.payload = std::move(ae);
            if (batch) im.pending.push_back(std::move(e));
            else TRADING_TRY(emit(std::move(e)));
        }
        for (auto& ia : c.pending_imperative_alerts) {
            if (!is_confirmed) continue;
            chart::OutputEvent e;
            e.type = chart::OutputType::Alert;
            e.bar_index = idx;
            ia.alert_id = im.alert_ids++;
            e.payload = ia;
            if (batch) im.pending.push_back(std::move(e));
            else TRADING_TRY(emit(std::move(e)));
        }
        c.pending_imperative_alerts.clear();
        for (auto& d : c.pending_diagnostics) {
            if (im.diagnostics_emitted >= limits_.max_diagnostics) break;
            ++im.diagnostics_emitted;
            chart::OutputEvent e;
            e.type = chart::OutputType::Diagnostic;
            e.bar_index = idx;
            e.payload = d;
            if (batch) im.pending.push_back(std::move(e));
            else TRADING_TRY(emit(std::move(e)));
        }
        c.pending_diagnostics.clear();
        if (!batch) TRADING_TRY(emit_objects());

        // Commit.
        if (is_confirmed) {
            if (im.saved_since_commit) {
                for (auto* node : im.all_nodes) node->commit();
                im.saved_since_commit = false;
            }
            c.state.commit();
            c.registry.commit();
            im.open_bar = false;
        } else {
            im.open_bar = true;
        }
        return {};
    };

    // A new bar while the previous one is still open: confirm the previous bar with its last data.
    if (new_bar && im.open_bar && n > 0) {
        const data::Bar prev = c.bar;
        TRADING_TRY(execute(n - 1, false, true, prev, 0, true));
    }

    TRADING_TRY(execute(index, new_bar, confirmed, ev.bar, ev.flags, realtime));
    if (realtime) im.seen_realtime = true;

    if (!realtime) {
        bool full = false;
        for (const auto& b : im.batches) full = full || b.values.size() >= limits_.history_batch_points;
        if (full || im.pending.size() >= limits_.history_batch_points ||
            (ev.flags & (kEventLastHistoryBar | kEventLastDatasetBar)) != 0)
            TRADING_TRY(flush_history());
    }
    return {};
}

}  // namespace trading::runtime
