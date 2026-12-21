# RaceMenu for Skyrim SE 1.7.104 (fork notice)

This repo builds **RaceMenu's `skee64.dll`** for Skyrim Special Edition 1.7.104. The rest of RaceMenu
(`RaceMenu.bsa`, `RaceMenu.esp`, `RaceMenuPlugin.esp`, `skee64.ini`) comes from the regular RaceMenu download, unchanged.

It is a modified version of [expired6978/SKSE64Plugins](https://github.com/expired6978/SKSE64Plugins),
based on upstream commit `eb39bdd`. Only `skee64/` is built and maintained here; `hudextension/` is
upstream code, left untouched and not built.

Modified by KatAfterDark (2026-11 onwards) to build and run on 1.7.104, plus fixes.
`git diff eb39bdd..kat/1.7` shows every change. The original licence (GPL-3.0) and copyright notices are unchanged.
