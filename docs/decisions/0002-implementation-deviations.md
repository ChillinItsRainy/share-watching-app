# 0002 — Implementation choices where the design left room or the environment differed

Each item records the simplest deterministic option chosen (design §0 item 3).

| Topic | Design | Implemented | Reason |
|---|---|---|---|
| Module layering | `swa_market` (L4) above `swa_history` (L3) | `swa_market` (calendars, master, provider interfaces) is below `swa_history`; `swa_demo` sits between | The history service needs exchange calendars to place daily bars and filter sessions. Dependencies remain acyclic and are enforced by CMake. |
| Secrets | QtKeychain | Windows Credential Manager via `CredWriteW/CredReadW` (`swa_base`); session-only memory elsewhere | One platform verified here; the interface (`SecretStore`) is where QtKeychain plugs in for macOS/Linux. |
| Editor highlighting | KSyntaxHighlighting | A small `QSyntaxHighlighter` for C++ | Avoids the KDE extra-cmake-modules build; MIT-compatible either way. |
| Time zones | date/tz + bundled tzdata | Own TZif reader (`trading::time::TimeZone`) with POSIX-footer rules, over the bundled IANA 2026f TZif files | No network or Windows registry dependency; tested for DST gaps and overlaps. |
| JSON in the app | nlohmann/json adapter | NTF uses nlohmann/json; Qt code uses `QJsonDocument` | Avoids converting at every Qt boundary. |
| Qt keywords | — | `QT_NO_KEYWORDS` for SWA targets | The NTF spec mandates `trading::signals`, which collides with Qt's `signals` macro. |
| Network thread | Dedicated thread for `QNetworkAccessManager` | The planner and QNAM live on the GUI thread (asynchronous, never blocking); parsing and SQL run on the thread pool | Same behaviour with less cross-thread plumbing. |
| Store connections | One writer + reader pool | One serialized connection per database (SQLite `FULLMUTEX`, WAL) | Simpler; adequate for the measured loads. |
| Engine outputs | Observer `on_output` + `snapshot()` | Observer receives ordered output-event batches (deltas) on the GUI executor; the host applies them to `chart::OutputModel` | Avoids copying full plot vectors at 30 Hz. |
| Descriptor after configure | `describe` before `configure` | The plugin also answers `describe` after `configure`, returning the configured declarations (input-dependent levels such as RSI 70/30) | Needed for input-dependent static declarations. |
| Session open levels | `StepLine` plot breaking at sessions | Drawing objects (line from session start to end + label), keeping the current plus N previous sessions | "Previous sessions = N" is a count of sessions, not bars. |
| Volume profile resolution | chart interval or 1 m via `security_lower_tf` | Chart interval only | Lower-timeframe requests are not implemented in this build of the Indicator Profile. |
| Trigger rules | Compiled into an internal static NTF study | Evaluated host-side with the NTF `signals` semantics over aligned operand arrays | Rule operands can be plots of *other* layers, which a plugin study cannot read. Alert-condition triggers come from studies. |
| Fake EODHD server | In-process HTTP + WebSocket server | A fake `HttpTransport` for planner tests; demo mode exercises the full data path offline | Fewer moving parts; the WebSocket path is exercised by the demo feed through the same hub topics. |
| Chart render cache | Per-layer `QImage` caches | One cache per window; the crosshair and legends redraw on top | Meets "crosshair motion redraws only the overlay" with less memory. |
| Intraday FX conversion | Same-interval FX bars | Previous daily close, labelled "approx. (daily FX)" (the design's documented fallback) | Intraday FX history would cost 5 calls per pair and range. |
| Capability detection from 403 | A feature whose endpoint returns 403 is marked unavailable | Intraday is marked unavailable after three 403s; REST 403s never disable WebSockets | A 403 can be per symbol (a market outside the plan, or the public demo token), not per feature. Verified against EODHD with the demo token. |
