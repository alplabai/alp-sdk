# Branching and merge policy

Concrete rules for branches, PRs, merges, pushes, and tags in the
Alp SDK repo.  This doc pairs with:

- [`docs/release-policy.md`](release-policy.md) — what gets
  released when (SemVer + LTS).
- [`docs/contribution.md`](contribution.md) — how to file an issue
  or PR.
- [`CODEOWNERS`](../CODEOWNERS) — who must review which paths.

If anything below conflicts with `release-policy.md`'s release-cut
procedure, release-policy wins (it's the version-bearing source).

## The hard rules (TL;DR)

1. **Nobody merges to `main`, `dev` or `release/*` without a PR.**
   No direct pushes.  Branch protection enforces this server-side on
   `main` and `dev`; no `release/*` branch or rule exists yet.
2. **Every PR requires at least one approving review.**  Including
   from a CODEOWNER for the touched paths.
3. **CODEOWNERS auto-request applies.**  If your PR touches
   `include/alp/`, `metadata/schemas/`, `scripts/alp_project.py`,
   `chips/`, `src/`, `firmware/`, `.github/`, or any other path
   listed in [`CODEOWNERS`](../CODEOWNERS), the matching owner
   **must** approve before merge.  Reviewer assignment is
   automatic on PR open.
4. **All required CI checks must pass.**  See the §"Required CI
   checks" table below.
5. **Force-push to protected branches is forbidden.**  Including
   for repo admins; the branch-protection setting is "Do not
   allow bypassing the above settings".
6. **Self-merging your own PR is forbidden.**  Even if you're the
   maintainer.  The approving review must come from a *different*
   account; if you're the only one on the project, the PR sits
   open until a co-maintainer joins (or until a delegated
   reviewer is invited specifically for that PR).
7. **Conversation threads must be resolved before merge.**  A
   reviewer "Requesting changes" blocks merge until the threads
   they opened are marked resolved.
8. **Signed commits required for `release/*` branches.**  On
   `main` they're recommended but not blocking; the rule that
   enforces them on `release/*` is created with the first such
   branch.

These rules apply uniformly to maintainers, contributors, and
admins.  Branch protection enforces only some of them today: the PR,
the required CI checks and the force-push ban.  Approvals, CODEOWNERS
review and resolved conversations are followed by convention; see
"PR requirements" below.

## Branch topology

```
                                  (tagged)         (tagged)
                                  v1.0.0           v1.0.1
                                    │                │
                                    ▼                ▼
release/v1.0 ──────────────────────●────cherry-pick──●──── (LTS, 24-month support)
                                  /                 / ▲
                                 / cherry-pick ↑   /  │
                                /  (sec patches)  /   │ tagged after stabilisation
main ───────────────●─────────────────────●─────────────── (tested, releasable baseline)
                    ▲                       ▲
                    │ dev → main            │ dev → main
                    │ (release gate:        │ (release gate)
                    │  bench/HW/CI passed)  │
dev ──●──────●──────●──────●──────●─────────●───────●─────── (shared integration; untested work)
      ▲      ▲             ▲      ▲                 ▲
      │      │             │      │                 │
   squash squash        squash squash            squash
   merge  merge         merge  merge             merge
      │      │             │      │                 │
   feat/A  fix/B        feat/C  docs/D           feat/E   ─── (feature branches:
      │      │             │      │                 │           branch off dev,
      └──PR──┘             └──PR──┘                 │           merge back into dev)
                                                   PR
```

Feature branches branch off `dev` and merge back into `dev` via PR
(squash merge: one commit on `dev` per PR).  `dev` is the
shared integration branch for not-yet-tested work.  Promotion of
`dev` → `main` is the **release gate**: it is crossed only after the
integrated work passes testing (bench / hardware / CI).  `main` is
therefore always a tested, releasable baseline, and version tags are
cut on `main`.

### Branches that exist

| Branch                                    | Purpose                                                                 | Direct push?            | Deletion policy                           |
|-------------------------------------------|-------------------------------------------------------------------------|-------------------------|-------------------------------------------|
| `main`                                    | Tested, releasable baseline.  Only `dev` merges in, after testing.      | **Forbidden**.  PR only. | Permanent.                                |
| `dev`                                     | Shared integration branch for untested work.  Feature branches merge here first. | **Forbidden**.  PR only. | Permanent.                                |
| `release/v1.0`                            | LTS branch (first LTS).  Lives 24 months from v1.0.0 tag.                | **Forbidden**.  PR only. | Permanent until LTS retires; then archive. |
| `release/v1.1`, `release/v1.2`, ...       | Future LTS branches once promoted.                                       | **Forbidden**.  PR only. | Permanent during their LTS window.         |
| `release/v1.0-rc`, `release/v1.1-rc`, ... | Short-lived release-candidate branches.  Cut from `dev` for stabilisation before the `dev` → `main` promotion + tag. | **Forbidden**.  PR only. | Delete after final tag lands.              |
| `feat/<topic>`, `fix/<topic>`, `docs/<topic>`, ... | Feature / fix / doc branches.  Branch off `dev`, merge back into `dev` via PR (squash merge).  Type prefix per the commit-message `<type>` set. | OK on the contributor's fork or branch. | Auto-deleted on PR merge.            |
| `dependabot/...`                          | Bot-created dependency-bump branches.                                    | Bot push only.          | Auto-deleted on PR merge.                  |
| `pre-1.0-archive/<tag>`                   | Frozen post-mortem snapshots of pre-1.0 tags.  Read-only.                | Read-only.              | Permanent.                                 |

### Branches that explicitly do NOT exist

- `develop` / `next` — `dev` is the single shared integration
  branch; we don't keep additional aliases for it.
- `staging` / `qa` — verification is by Twister (CI) plus an
  explicitly-invoked bench run for on-silicon coverage (see
  `docs/ci/HW-IN-LOOP.md`), not by a dedicated branch.  `dev` is the
  integration branch; the `dev` → `main` promotion is the gate those
  verification runs guard.
- Long-lived per-contributor `master` clones — fork-based PRs only.

## What lands where

All new work lands on `dev` first (via a feature branch + PR); it
reaches `main` only after testing, when `dev` is promoted at the
release gate.

| Change type                                 | Target branch                       | Required?                             |
|---------------------------------------------|-------------------------------------|---------------------------------------|
| Feature, refactor, ABI addition             | `dev`                               | Always.  Promoted to `main` at the release gate. |
| Bug fix to current pre-release              | `dev`                               | Always (pre-1.0; no LTS branches yet). |
| Bug fix to active LTS (post-1.0)            | `dev` first, then cherry-pick to `release/v<MAJOR>.<MINOR>` | Both — fix lands on `dev` (and reaches `main` at the release gate); the cherry-pick to LTS is the **backport PR**. |
| Critical security fix to active LTS        | `release/v<MAJOR>.<MINOR>` directly, then forward-port to `dev` | Either order; both must land. |
| Doc-only change                             | `dev`                               | Same PR rules as code.                |
| CI workflow change                          | `dev`                               | Requires `@alpCaner` review (CODEOWNERS `/.github/`). |

### Backport flow (post-1.0)

```
1. Fix lands on dev (PR_A, squash merge), and reaches main when
   dev is next promoted at the release gate.
2. Open PR_B against release/v1.0 with the same commit
   cherry-picked.  Title prefix: "[backport v1.0]".
3. PR_B description links PR_A.
4. CI runs the same checks on PR_B as PR_A.
5. Merger is the maintainer who landed PR_A or the LTS owner.
6. After PR_B merges, a v1.0.x tag may follow per release-policy.md
   §"Security backports" / §"Release-cut procedure".
```

## Merge rules

### PR requirements

The table below is the intended policy for `main` and `release/*`.  The
last column says what branch protection on `main` enforces today
(measured 2026-12-18); the rest is followed by convention.  The same
review + CI gates also apply to PRs that merge a feature branch into
`dev`; the `dev` → `main` promotion is a PR like any other and is held to
the full `main` gate set.

| Gate                              | Policy for `main`   | Policy for `release/*`       | Enforced by the server on `main` today |
|-----------------------------------|---------------------|------------------------------|-----------------------------------------|
| At least 1 approving review       | Yes                 | Yes (LTS owner or maintainer). | **No**: a PR is required, with 0 approvals. |
| CODEOWNERS approval               | Yes (auto-requested) | Yes.                        | **No**.                                 |
| All required CI checks pass       | Yes (see list below) | Yes.                        | Yes.                                    |
| Branch is up-to-date with target  | Yes                 | Yes.                         | Yes.                                    |
| Conversations resolved            | Yes                 | Yes.                         | **No**.                                 |
| Signed commits                    | Recommended; required for `release/*`. | Required. | **No** (only recommended on `main`).    |
| Force-push to the protected branch | **Forbidden** (admins included). | **Forbidden**.  | Yes.                                    |
| Direct push (non-PR) bypass        | **Forbidden** (admins included). | **Forbidden**.  | Yes.                                    |

No `release/*` branch exists yet, and neither does a protection rule for
that pattern; it has to be created with the first one.

`dev` has the same server settings as `main` with two differences.  It
requires fewer CI contexts (see below), and a PR into `dev` does **not**
have to be up to date with `dev` (`required_status_checks.strict` is
`false`), so it can merge as soon as its required checks are green.
There is no merge queue either: the `dev merge queue` ruleset is
disabled (#3184).  The trade-off is that two PRs which are green on their
own can still break `dev` together; the nightly full `pr-twister` run on
`dev` is the backstop.

### Required CI checks

Every PR targeting `dev`, `main`, or `release/*` must pass these
workflows.  This is the policy; "What the server enforces today" below
lists the contexts that actually block a merge:

- `pr-static-analysis` — lints, clang-tidy, shellcheck.
- `pr-doxygen` — zero warnings across `include/alp/*.h`.
- `pr-plain-cmake` — non-Zephyr build path stays clean.
- `pr-twister` — Zephyr `native_sim` + matrix builds.
- `pr-metadata-validate` — metadata and `board.yaml` schema
  validation, the `scripts/check_*.py` gates and the `tests/scripts`
  pytest suite, on every PR into `dev` and `main`.
- `pr-generated-files` — `soc_caps.h` + ABI snapshot in sync.
- `pr-abi-snapshot` — **post-1.0 only**.  Flags removed /
  signature-changed `[ABI-STABLE]` symbols.

Pre-1.0 the `pr-abi-snapshot` gate is informational (allowed to
break the seal alongside a CHANGELOG entry).  Post-1.0 it's a
hard gate.

**What the server enforces today.**  Branch protection names *required
contexts* (job names), not workflows.  `dev` requires nine:
`clang-format · diff-only`, `distro install · all`,
`twister · native_sim/native/64`, `python-smoke · all`,
`metadata-validate · all`, `doc-drift · all`, `generated-files · all`,
`doxygen · all` and `tan-build · all`.  `main` requires the same nine plus
`plain-cmake · all` and `abi-snapshot · all`.  `strict` (the PR must be up
to date with its target) is `false` on `dev` and `true` on `main`.

`clang-format · diff-only`, `doc-drift · all` and
`metadata-validate · all` (#3186) run in full on every PR.  Each other
context passes without its full check when its own filter finds no
relevant changed file: a path list in the workflow's `detect` job, or
`scripts/select_checks.py` for twister.  Such a skip is only as good as that
filter, so a new input to a check must be added to it.  One more exception:
`python-smoke · all` does not block on a macOS leg that was cancelled before
GitHub gave it a runner, as long as every other leg passed (#3158).

Changing this set is a repository-settings change,
not a workflow edit; read the live value with
`gh api repos/alplabai/alp-sdk/branches/<branch>/protection/required_status_checks`.

### Merge method

- **Feature branch → `dev`**: **squash merge**
  (`gh pr merge --squash`).  One PR = one feature branch = one commit on
  `dev` = one CHANGELOG entry.  This is a convention, not a server rule:
  the repository allows all three merge methods, and nothing has forced
  squash since the merge queue was disabled (#3184).
- **`main` → `dev`** (the post-release back-merge): **merge commit**
  (`gh pr merge --merge`), so the release stays an ancestor of `dev`.
  See [`release-policy.md`](release-policy.md), "Back-merge `main` ->
  `dev`".
- **`dev` → `main`** (the release gate): **merge commit with
  `--no-ff`**, crossed only after the integrated work passes testing
  (bench / hardware / CI).  This is the promotion that keeps `main`
  a tested, releasable baseline; tags are then cut on `main`.
- **`release/*`**: **cherry-pick from `main` + merge commit**.
  The cherry-pick should keep the original SHA's commit message
  prefixed with `(cherry picked from commit <sha>)` so the
  backport trail is auditable.
- **Never**: plain fast-forward merge that erases the branch
  boundary on `dev` or `main` (creates topology
  noise + makes bisect harder).

### Reviewing a PR whose head is a `dev` merge

Merging `origin/dev` into a feature branch stays the convention here.
One side effect to know: with a `Merge origin/dev into <branch>` commit at
the branch head, GitHub's rendered PR diff ("Files changed", and
`gh pr diff`) has been observed to disagree with the actual tree at the
head -- a reviewer can be shown a hunk naming symbols or values that don't
exist at `HEAD` (see #2349). Before acting on a reviewed hunk, confirm it
against the head itself:

```sh
head=$(gh pr view <PR> --json headRefOid -q .headRefOid)
git fetch origin "$head"
git show "$head:<path>"                          # the file as it really is
git diff "$(git merge-base origin/dev "$head")" "$head" -- <path>
```

### Commit-message style (enforced informally; pre-commit hint)

```
<type>(<scope>): <short summary> (§C.<N>)

<body explaining WHY, not WHAT.  The diff shows WHAT.>

<optional: validators run, expected CI outcome.>
```

`<type>` is one of `feat`, `fix`, `refactor`, `docs`, `test`,
`ci`, `chore`, `perf`.  `<scope>` is the touched subtree
(`gd32-bridge`, `examples`, `ci`, `vendor-sdks`, ...).
The `§C.<N>` tag matches the marker in `CHANGELOG.md` for the
session-of-record (see §C.* convention in CHANGELOG).

**Don't add `Co-Authored-By: Claude` footers.** Per the
maintainer convention, commits attribute solely to the
maintainer (or to whichever human ran the keyboard).

## Push policies

### Maintainers and contributors

- Nobody — including admins — pushes directly to `main`, `dev` or
  `release/*`.  Branch protection enforces this server-side on
  `main` and `dev`.
- Fork-based or feature-branch pushes are unrestricted; CI
  runs on push for any branch.
- Force-push to feature branches is fine while the PR is in
  draft; once review starts, prefer additional commits (the
  branch is squashed into one commit on `dev` at merge time).
- Force-push to `main`, `dev` or `release/*` is forbidden (enforced
  server-side on `main` and `dev`).  If a bad merge lands, **revert
  via PR** rather than force-resetting.

### Tags

- All version tags (`v0.5.0`, `v1.0.0`, `v1.0.1`, ...) are
  **signed** (`git tag -s`).
- Tag creation triggers `.github/workflows/release.yml` (§C.27
  SLSA-L3 release pipeline).
- Once pushed, a tag is **never deleted or re-pointed**.  If a
  tag was created in error, a new tag with a `+1` patch
  number is the only allowed fix.
- Lightweight tags are forbidden — `git tag <name>` without
  `-s` will fail the release pipeline's "tag is signed" check.

### Pushing tags to the wrong branch

Tags are commit-level (not branch-level) in git, but the release
workflow uses the tag's commit's first-parent ancestry to decide
whether the tag was cut from `main` or `release/v<N>`.  If you
accidentally tag from a feature branch, the release pipeline
refuses to publish and a new tag from the correct branch is
required.

## Branch protection settings (GitHub-side)

The tables below are the live settings, read from the GitHub API on
2026-12-18.  The live settings are the authoritative copy; re-read them
with `gh api repos/alplabai/alp-sdk/branches/<branch>/protection`.  Only
`main` and `dev` are protected.  Where policy asks for more than the
server enforces, see the table in "PR requirements" above.

### `main` and `dev`

| Setting                                                | `main` | `dev` |
|--------------------------------------------------------|--------|-------|
| Require a pull request before merging                  | On     | On    |
| Required approvals                                     | 0      | 0     |
| Dismiss stale approvals when new commits are pushed    | Off    | Off   |
| Require review from Code Owners                        | Off    | Off   |
| Require approval of the most recent reviewable push    | Off    | Off   |
| Require status checks to pass before merging           | On, 11 contexts | On, 9 contexts |
| Require branches to be up to date before merging (`strict`) | On | Off  |
| Require conversation resolution before merging         | Off    | Off   |
| Require signed commits                                 | Off    | Off   |
| Require linear history                                 | Off    | Off   |
| Lock branch                                            | Off    | Off   |
| Do not allow bypassing the above settings (`enforce_admins`) | On | On  |
| Restrict who can push to matching branches             | Off    | Off   |
| Allow force pushes                                     | Off    | Off   |
| Allow deletions                                        | Off    | Off   |

With a pull request required and `enforce_admins` on, nobody can push
directly to either branch, admins included.

| Required context                 | `main` | `dev` |
|----------------------------------|--------|-------|
| `twister · native_sim/native/64` | Yes    | Yes   |
| `clang-format · diff-only`       | Yes    | Yes   |
| `distro install · all`           | Yes    | Yes   |
| `python-smoke · all`             | Yes    | Yes   |
| `metadata-validate · all`        | Yes    | Yes   |
| `doc-drift · all`                | Yes    | Yes   |
| `generated-files · all`          | Yes    | Yes   |
| `doxygen · all`                  | Yes    | Yes   |
| `tan-build · all`                | Yes    | Yes   |
| `plain-cmake · all`              | Yes    | No    |
| `abi-snapshot · all`             | Yes    | No    |

### `release/*` (not configured)

No `release/*` branch or protection rule exists yet.  The plan for the
first one is the `release/*` column of "PR requirements" above, plus the
settings below.  All of them are planned; none is configured:

- ✅ Require signed commits (**required**, not optional)
- ✅ Require approvals: **2** (one of which MUST be `@alpCaner`
     or the LTS-owner-of-record), from a different account than the
     PR author.  Backport PRs to a live LTS branch are visible
     enough that a second pair of eyes is cheap insurance.
- ✅ Dismiss stale pull request approvals when new commits are pushed
- ✅ Require approval of the most recent reviewable push
- ✅ `pr-abi-snapshot` added to required checks (post-1.0)
- ✅ Do not allow bypassing the above settings (admins included, no
     bypass list)
- ❌ Require linear history (off)
- ❌ Lock branch (off)
- ❌ Allow deletions (off)
- ✅ Restrict who can push to matching branches: empty list (PR
     only; the "restricted push list" is belt-and-braces, not the
     primary gate)

### Tags

The `release tags immutable` ruleset is active on `refs/tags/v*`, with no
bypass actors:

- ✅ Restrict updates: existing tags cannot be moved or force-pushed.
- ✅ Restrict deletion: existing tags cannot be deleted.
- ❌ Restrict creation: off.  By policy only `@alpCaner` (and trusted
  release runners) creates `v*.*.*` tags; the server does not enforce it.

## Hotfix flow

If a critical fix needs to land on `release/v1.0` before its
corresponding patch can sit on `dev` (and reach `main` at the next
release gate):

```
1. Cut a hotfix branch from release/v1.0:
   git checkout -b fix/hotfix-cve-123 release/v1.0

2. Make the fix.  Cherry-pickable single commit if possible.

3. PR_A → release/v1.0.  All gates required.

4. After PR_A lands + v1.0.x is tagged, forward-port:
   git checkout -b fix/cve-123-forward dev
   git cherry-pick <PR_A's commit>

5. PR_B → dev.  Title prefix "[forward-port from release/v1.0]".

6. PR_B can land normally; CI may have evolved between
   release/v1.0 and dev, so the cherry-pick may need rebases.
   The fix reaches main when dev is next promoted at the
   release gate.
```

Security backports follow this flow plus the embargo procedure
in [`docs/security-advisories.md`](security-advisories.md).

## What to do when things go wrong

### "I pushed to the wrong branch"

If on a feature branch: just fix locally and re-push.  CI
re-runs.

If somehow to `main` (shouldn't be possible with branch
protection): the maintainer reverts via PR.  Force-reset is
**never** the answer.

### "I tagged the wrong commit"

A new tag with `+1` patch number from the correct commit is the
only allowed fix.  The release pipeline ignores the old tag.

### "A merged PR breaks CI on main"

1. Open a revert PR (`git revert <merge-sha>` on a feature
   branch + PR back to `main`).
2. Land it through the normal PR flow.
3. The original author opens a follow-up PR with the fix
   addressing the regression.

Never disable CI or push directly to "fix it quickly" — that
breaks the gate-everything-with-a-PR invariant.

## Cross-reference

- Release cadence + LTS semantics: [`docs/release-policy.md`](release-policy.md).
- Per-version cadence: [`VERSIONS.md`](../VERSIONS.md).
- Security disclosure / embargo: [`docs/security-advisories.md`](security-advisories.md).
- Reviewer assignments: [`CODEOWNERS`](../CODEOWNERS).
- PR template (what each PR description should contain):
  `.github/PULL_REQUEST_TEMPLATE.md` (in the repo root, alongside
  CODEOWNERS).
