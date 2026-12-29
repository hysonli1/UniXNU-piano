# work-rules.md — how work is done in UniXNU-piano

`AGENTS.md` defines **where** to change and what must not change; this file defines **how** to
proceed, verify, and report. Priority on conflict: **user instruction > `AGENTS.md` >
`work-rules.md`**. Applies to every session and subagent.

## 1. One verifiable step at a time

- One turn advances one verifiable goal; unrelated findings go to the module's "next steps" or
  the report, not into the same change.
- Long tasks advance along the shortest path: compiles -> host tests/gate -> (only when inputs
  exist) device evidence. Plan with a todo list when there are several steps.
- Parallel work is allowed only for read-only audits or disjoint write domains; the parent
  agent owns integration and the final diff review.

## 2. Evidence discipline

- **Read**: `file:line` plus the quoted line (short). Never invent line numbers.
- **Run**: command + exit status + key output (or log path). "Cannot run" is a finding: state
  the missing prerequisite (sandbox, permission, device, input).
- Mark claims as `measured` / `read` / `pending validation` / `ruled out` (with the evidence
  that ruled it out). Do not present a "should work" as a result; write the verification
  method instead.
- Host results are host results: do not claim boot, GPU, display, storage, input or Wi-Fi
  behavior without on-device evidence. Report each hardware area separately.

## 3. Write domains and dangerous operations

- A subagent writes only the absolute paths its parent assigned; everything else (especially
  `../UniXNU/`, `../uefi-piano/`, `../refs/`, `package/soc/Qcom/`, `package/core/Board/`,
  `board.toml`, `feeds.toml`, `porting.toml`, `dts/`) is read-only for it.
- Never overwrite `package/core/Common/types.h`. Never create
  `package/core/Common/hwmonitor/` until task 3 decides its fate.
- No `git push`, remote changes, force/history rewrites, or commits without explicit review
  instruction. No `git reset --hard` or destructive cleanup of others' work.
- Flash/erase/partition-table/GPT/NVRAM changes, formatting, and other irreversible device
  operations require explicit user approval for that exact operation; snapshot first, then
  verify by reading back.

## 4. Gates are not negotiable

- Before reporting "done": run `bash scripts/check-device.sh` from the repository root. It
  executes `scripts/piano/check-modules.py`, checks `../UniXNU` is untouched (when present),
  and runs every `package/**/tests/run-host-tests.sh`.
- Also run the affected module's host suite directly, e.g.
  `bash "$WS/UniXNU-piano/package/core/Common/tests/run-host-tests.sh"`.
- A failing gate means a precondition is missing or a rule is violated. Never weaken, skip,
  or delete a check to make it green; fix the cause or report the blocker to the parent.
- If the gate reports files owned by another in-flight task (for example Qcom/Board still
  being created), report the exact failures; do not edit outside your write domain.
- No "pass" claim without a command and its exit status.

## 5. Paths, quoting, and make

- The workspace root path ends with a space. In every bash command, quote every variable and
  path expansion under it: `WS="/.../unixnu-piano "; "$WS/UniXNU-piano/..."`.
- Prefer the `read`/`write`/`edit`/`glob`/`grep` tools for source inspection/editing over
  shell redirection; shell use for file content is fine for mechanically generated files.
- GNU make does not reliably accept spaces in path variables: run from the repository root
  with a relative file, `make -f scripts/piano/piano.mk <Module>` (optionally
  `make -C "$WS/UniXNU-piano" -f scripts/piano/piano.mk ...`). Never pass an absolute `-f`.

## 6. Code rules quick reference

- `package/` `.c/.cpp/.h` (except `types.h`): include `types.h` directly; use
  `UINT*/INT*/BOOL/CHAR8/ADDRESS/BYTES/OFFSET` and the `BIT/MASK/ARRAY_SIZE` macros only.
- L0/L0.5: zero heap, zero static constructors (check via the archive gate), no IOKit/XNU
  headers, pure C11/C++20, host-testable. L0 cannot depend on L0.5/L1/L2/L3; the DAG is
  `Common <- OsProfile`, `Common <- Qcom`, `Common + Qcom <- Board`,
  drivers -> subset of L0..L2.
- No retired-board identifiers/comments anywhere in `package/` or `scripts/piano/`.
- `hwmonitor/` stays absent until task 3 decides.

## 7. Definition of done

1. The affected host tests pass; `scripts/check-device.sh` passes (or the only failures are
   clearly identified as another task's in-flight files, reported verbatim).
2. The diff contains only files in the assigned write domain; `git status --short` shows only
   intended changes; no generated artifacts or temporary files inside the repository.
3. The report lists created/modified file groups, exact commands and results, exported
   interfaces that integration must confirm, and any unresolved blockers/decisions.
4. Do not commit or push unless the parent/user explicitly asks. Leave the tree ready for the
   parent's review.
