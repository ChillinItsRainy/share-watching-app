# 0006 — One MA script, one line per indicator; fills are layer items

Refines 0005.

## Decision

- **SMA and EMA are one script, `swa.ma` (MA).** Its Type input chooses SMA, EMA, SMMA (RMA), WMA or
  VWMA. It always outputs one line.
- **MA has no smoothing.** A signal line is a second MA (a longer length or another type) and a
  Fill between the two shades their crossovers. (An earlier revision let smoothing replace the MA
  line; it was removed at the owner's request, 28 Nov 2026.) The Bollinger Bands that came with
  smoothing are gone, since they were extra lines.
- **RSI's smoothing replaces its line rather than adding one**: the shown line is the chosen
  average of the RSI (with its own length).
- **Shading between lines is a Fill item in an indicator layer**, not part of a script. A fill
  names a centre line and an outlier line (plotted lines or levels of any indicators in the window,
  in one pane) and two colours: outlier above the centre, outlier below. Runs split at crossings.
  Fills are drawn under every indicator line of their pane, so they never cover the source lines.
- RSI drops its built-in overbought/oversold shading (it used hidden helper lines); the same
  result is a Fill with outlier = RSI and centre = a level.

## Choices made where the request left room

| Topic | Chosen | Reason |
|---|---|---|
| Saved charts using `swa.sma` / `swa.ema` | Converted on load to `swa.ma` with Type SMA or EMA (named "MA"); the old ids still work in `--indicators` and `add_indicator` | Existing workspaces and setups keep their averages |
| Smoothing inputs | MA: none (saved smoothing values are dropped). RSI: new keys `smooth_type` / `smooth_length`; old `smoothing`, `smoothing_length`, `bb_mult` values are dropped | RSI's smoothing changed meaning (a separate line before, the line itself now); reusing the keys would silently change saved lines |
| RSI smoothing kept | Yes | A smoothed RSI cannot be built from two lines: the MA script averages price, not another indicator |
| RSI smoothing default | None (was SMA 14) | The RSI line is the RSI unless smoothing is chosen |
| VWAP bands | Kept as lines of the VWAP script | They need the volume-weighted standard deviation since the anchor, which only the script has; they are part of VWAP as in commercial charting apps, not a smoothing of it |
| Lines a fill can use | Visible plotted lines (line, step line, area) and levels; not histograms, shapes or hidden helper plots | Fills are between lines |
| Removed built-ins in a copied bin folder | The bundling step removes bundled sources and modules of built-ins that no longer exist in the source tree | Otherwise SMA/EMA would linger as built-ins in `bin` |
