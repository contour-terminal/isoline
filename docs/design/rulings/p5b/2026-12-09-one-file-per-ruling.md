# One file per ruling

*Ruled 2026-12-09 on the contributor-flow feedback from Tasks 0a and 0c (#72, #74); supersedes the Rulings
log's "where rulings live" entry of the same day.*

**Ruling:** new P5b rulings are files of their own in `docs/design/rulings/p5b/`, named
`YYYY-MM-DD-<slug>.md` and in the format of this directory's README, and the design doc's Rulings log stays as
the history up to 2026-12-09 — **why:** one append-only list in the design doc made every task that applies a
ruling edit the same lines, so parallel pull requests conflicted on it — **cost if wrong:** the rulings are
spread over files rather than read top to bottom on one page; the directory listing, ordered by date, is the
log.
