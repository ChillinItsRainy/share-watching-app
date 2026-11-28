# 0004 — Layers hold their items; setups are saved per symbol

## Decision

- **Layers are containers.** Indicator layers hold indicators, trigger layers hold triggers and
  drawings layers hold drawings. Visibility, z-order, opacity and lock belong to the layer and apply
  to everything on it. Items move between layers of the same kind. One layer of each kind is the
  *target* for new items; clicking a layer in the layer manager selects it.
- **A layer's only link to the chart is the window's axes.** Drawings keep time and price anchors on
  every chart type. On Renko and Kagi, a time maps to the brick formed at that time (brick times are
  made strictly increasing), so the same drawing shows on time-based and brick charts.
- **Layers are per window**, drawings included. They are saved in the workspace with the window.
- **Setups.** The layer manager's **Save** stores the window's chart settings and layers as the setup
  for its symbol. *Save as default* stores the setup for symbols without their own, and carries no
  drawings, because drawings belong to the symbol they were drawn on. *Load default* applies it.
  A window loads the setup of each symbol it switches to, or else the default.
- **Main-window Save as… / Load…** save and restore every window with its layers (named workspaces).

## Choices made where the request left room

| Topic | Chosen | Reason |
|---|---|---|
| Switching symbol with no saved setup and no default | Keep the window's layers and chart settings; drop its drawings | Browsing symbols does not lose indicators before any setup has been saved; drawings never carry to another symbol |
| Unsaved changes when switching symbol | Ask *Save / Discard / Cancel* only when the switch would lose something (a saved setup replaces the layers, or the window has drawings); *Cancel* keeps the window on its symbol | Protects drawings without asking on every switch |
| What a setup contains | Chart type and options plus layers; not interval, session, adjustment or currency mode | Those are per-window viewing choices; the request ties setups to symbols, not intervals |
| Earlier storage | The per-symbol `drawing` table is dropped by user.db migration v2 (the database is backed up first); workspaces in the earlier one-item-per-layer format are converted on load | The previous format had no users outside development |
