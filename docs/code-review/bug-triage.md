# Product BUG-note ledger

[bug-notes.tsv](bug-notes.tsv) indexes explicit `BUG:` comments in tracked product C, C++, Rust, and extension sources. It includes source and header mentions separately, so a row count is neither a count of distinct defects nor proof that a defect is present on this revision. Historical archives, third-party code, and tests are outside this index. Use the file and line to check the actual path before changing behavior.

[bug-triage.tsv](bug-triage.tsv) records the initial priority and work unit for each note. S1 covers possible memory unsafety, collection integrity loss or concurrency hazards. S2 covers behavior, error handling, and other product defects. S3 covers presentation and documentation. Initial priorities reflect the reported impact; a note can describe a conditional, superseded, or duplicated issue. Confirm before closing it. The first tracked S1 work units are:

| Unit | What to verify | Closure evidence |
| --- | --- | --- |
| `concurrency` | Domain mutations, paused frame readers, worker scheduling and publication | Enable the domain suite, compare policy modes, and pass exact-head TSan on concurrent paths. |
| `allocation-failure` | The collector's minor evacuation and startup rollback under allocator denial | Use the fail-after driver with ASan on the actual phase. Show cleanup and a usable VM or a clean failed initialization. |
| `memory-safety` | Reported bounds, lifetime and native callback ownership issues | Resolve or disprove each ID using the cited product path, with an executable regression for confirmed cases. |

Run `python3 scripts/quality/bug_notes.py --check` to verify the index. A new or edited note needs an explicit triage decision. A line shift preserves the ID; a wording change deliberately needs review. Remove the triage ID when removing its source note. Run the generator without `--check` to refresh the published paths and line numbers.
