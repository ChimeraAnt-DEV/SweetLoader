# Host test fixtures

- `bebasneue.ttf` — Bebas Neue Regular, a small static face that `MenuThemeTest` loads so it can
  build an ImGui font atlas. It is copied from the client's `app/src/main/res/font/bebasneue.ttf`
  so the host suite is self-contained: a standalone checkout of this repository has no parent app,
  and the test must not depend on one. Any valid TrueType face works; this one is small and static,
  which keeps the atlas build deterministic across `stb_truetype` versions.
  Licensed under the SIL Open Font License 1.1 (see `OFL.txt`), copyright © 2010 Dharma Type.
