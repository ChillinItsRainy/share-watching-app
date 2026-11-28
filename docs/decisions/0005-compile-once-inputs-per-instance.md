# 0005 — Scripts compile once; inputs are set per instance (as in commercial charting apps)

(SMA/EMA, smoothing lines and script-built fills were later revised by 0006.)

## Decision

- A script's module is built once. Each chart instance stores its own input values (NTF
  `input_overrides_json`); changing them re-runs `define()` in the loaded module. Several
  instances of one script with different inputs (EMA 7, 14 and 20) share one module.
- Inputs are edited in Settings, opened from the layer manager, the legend (gear button or
  double-click) or a double-click on a plotted line. Edits preview live; **OK** keeps them as one
  undo step, **Cancel** restores the previous settings. A **Defaults** menu resets to the script's
  defaults or saves the current settings as the default for new instances.
- The built-in scripts expose inputs like those of commercial charting apps (offset, smoothing type and length,
  Bollinger Bands, anchor periods, band modes and multipliers, divergence, rows layout, volume
  type, placement). Plot colours, widths and visibility live in the Style tab, not in inputs.
- Plots that an input switches on are always declared (hidden and empty when off), so plot ids and
  Style-tab settings stay stable across input changes.

## Choices made where the request left room

| Topic | Chosen | Reason |
|---|---|---|
| Default values | Kept the existing defaults where an input already existed (SMA/EMA length 20); new inputs use the usual defaults of commercial charting apps (smoothing None for SMA/EMA, SMA 14 for RSI, VWAP band #1 on) | Charts saved earlier keep looking the same unless the new input is the usual default behaviour |
| Inputs removed from the built-ins (line colour and width of SMA, EMA, ATR, RSI, VWAP; VWAP `bands`; volume profile `width`, `show_poc_va`) | Dropped; saved values for them are removed from the layer when it is next attached, without a warning | Colours and widths moved to the Style tab; the replacements are new inputs |
| Option values kept for compatibility | VWAP anchor keys `regular` and `extended` are still the session anchors | Saved charts with those values keep working |
| Framework additions | `PlotOptions::offset` (descriptor `"offset"`, absent = 0), `ta::vwma`, `b.ta().ma(type, …)` | MA inputs like those of commercial apps need them; older hosts read descriptors unchanged |
| RSI divergence | Regular divergences only (no hidden divergences), pivots 5 bars each side, 5–60 bars apart, newest 200 kept | The usual RSI default in commercial apps; keeps within the drawing-object budget |
