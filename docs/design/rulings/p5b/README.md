# P5b rulings

The owner's rulings on P5b ([the design](../../p5b-compiler-language-completion.md)), one file each. A ruling
is made on the task's issue, where the disagreement was raised. The pull request that applies it adds its
file here, so tasks running in parallel never edit the same list and never conflict over it. The design
doc's *Rulings log* holds the rulings up to 2026-12-09 and receives no new entries.

## A ruling's file

Name it `YYYY-MM-DD-<slug>.md`: the date of the ruling, and a few words of what it is about, in lower case
with hyphens (`2026-12-09-one-file-per-ruling.md`). Two rulings of one day differ in their slug.

```markdown
# <What was ruled, as a short title>

*Ruled YYYY-MM-DD on #<issue>; applied by #<pull request>.*

**Ruling:** what was decided — **why:** the reason — **cost if wrong:** what it costs if the ruling
turns out wrong, and how that would show.

<Optional: details, measurements, the decisions (D1–D29) it amends, links.>
```

The three parts of the ruling line are required, in that order: *Ruling: what — why — cost if wrong.* A
ruling that amends a decision also adds an *Amended YYYY-MM-DD* line to that decision in the design doc,
linking here.

A finding (a measurement or a fact a task established, such as Task 0c's hardware table) takes the same
file and name, with **Finding:** in place of **Ruling:**.

Rulings are not edited after they merge. One that reverses an earlier ruling is a new file that names
the one it supersedes.
