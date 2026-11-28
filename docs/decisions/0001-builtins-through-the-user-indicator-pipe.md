# 0001 — Built-in indicators are produced by the user indicator pipe

**Status:** accepted (owner instruction, 27–28 Nov 2026). Supersedes design §13.5 "compiled into
the application as static studies".

## Decision

Every default indicator the brief asks for — SMA, EMA, VWAP (09:30 ET / 04:00 ET anchors), ATR,
RSI, session open levels and volume profile — is an ordinary indicator script in
`indicators/<id>/` (`script.json`, `study.hpp`, `plugin.cpp`, `CMakeLists.txt`), identical in form
to a script created with *New indicator…*. At start-up SWA:

1. lists the built-in and user scripts (`ScriptRegistry`);
2. builds each with the **BuildService** (`cmake -G Ninja` against the indicator SDK, then
   `cmake --build`), the same code path as *Build* in the script editor. A build is cached by a
   hash of the sources, the SDK and the compiler, so later start-ups reuse the module;
3. loads each module with the **PluginManager** (trust gate, SHA-256, Zone.Identifier refusal,
   shadow copy) through the NTF C ABI v1;
4. creates every indicator layer with `plugin::create_plugin_study()`.

There is no static fast path. *Edit script* on a built-in opens its read-only source with
*Duplicate to My Scripts*; the copy is an editable user script with a new id.

`ShareWatchingApp --build-indicators` runs steps 1–3 headless and exits with the result.

## Consequences

- The scripting interface is proven by the product's own indicators: anything a built-in does, a
  user script can do.
- A C++20 toolchain, CMake and Ninja are needed on the machine that builds the modules. Release
  packages should ship pre-built modules produced by this same pipeline (or bundle the tools, as
  design §13.7 already plans).
- Performance is unchanged in practice: the plugin runs the study in an embedded `StudyRunner`, and
  history plot points cross the ABI in batches of up to 4,096 (design §13.4 item 3).
- On Windows with Smart App Control in enforcement mode, unsigned modules built locally may be
  refused (see 0008).
