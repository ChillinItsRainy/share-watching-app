# Contributing to Share Watching App

Thank you for helping. Please read this before opening a pull request.

## Licence and sign-off

- The project is licensed under **Apache-2.0**. Contributions are accepted under the same
  licence ("inbound = outbound"). There is no CLA.
- Every commit needs a Developer Certificate of Origin sign-off: `git commit -s`.
- Every source file starts with `// SPDX-License-Identifier: Apache-2.0` (or `#` in CMake files).
- **Never copy code** from other projects, in particular the ones surveyed in
  `open_source_market_apps_analysis.md` (several are AGPL-3.0 or GPL). Write it clean-room.
- New dependencies must be permissive (MIT, BSD, Apache-2.0, BSL-1.0, public domain) or LGPL
  linked dynamically. Add them to `THIRD_PARTY_NOTICES.md`. GPL, AGPL and SSPL are not allowed.

## Data rules

- Never commit market data, API keys or recorded vendor responses. Test fixtures are synthetic.
- Never fabricate prices or present provisional, converted or synthetic data as final data.

## Building

See `README.md`. Work offline with **demo mode** (`ShareWatchingApp --demo`): synthetic
instruments, a synthetic live feed and no API key.

## Tests

- `ntf_tests`: framework golden vectors (NTF spec §18), runtime rollback, time zones, sessions,
  the built-in indicators in-process and through the plugin ABI.
- `swa_tests`: coverage arithmetic, aggregation, transforms, FX, portfolio, search, store rules,
  trigger rules, compiler-output parsing and the request planner (with a fake transport).

Run them with `ctest --preset default` or directly from `build/bin`.

## Coding style

C++20, 4-space indentation, `snake_case` functions and variables, `PascalCase` types. Module
dependencies follow the layering in the design (§4.1); `swa_ui` performs no I/O and holds no
caches. Qt keywords are disabled (`QT_NO_KEYWORDS`): use `Q_SIGNALS`, `Q_SLOTS` and `Q_EMIT`.

## Indicators

Built-in indicators live in `indicators/` and are ordinary user scripts: they are compiled and
loaded through exactly the same pipeline as your own scripts (`docs/decisions/0001`). A change to
a built-in must keep its golden tests in `tests/framework/test_builtins.cpp` passing.
