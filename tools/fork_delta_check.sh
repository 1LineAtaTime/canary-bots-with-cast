#!/usr/bin/env bash
# fork_delta_check.sh: durability guard for the bot fork. Run after every merge from upstream or from the parent fork.
# A non-zero exit means a rule was violated.
#
# Rule 1 (blocking): no fork-owned file under data-otservbr-global/migrations/.
#   The bot schema is out of the numbered chain (database/bots/*.sql, #150), so `db_version`
#   tracks upstream only. A fork-owned datapack migration (our old 62.lua) sets db_version past
#   upstream's head, and the stock runner then never applies upstream's next migrations
#   (it runs a file only when fileVersion > db_version). Put runtime fork migrations in data/migrations/ instead.
#
# Rule 2 (blocking): every upstream file the fork modifies has a row in FORK_DELTA.md.
#   "Modified" = present at the merge-base with the base ref and different at HEAD. The row is
#   the file's path in backticks. A file with no row means the merge worklist was incomplete: the
#   next sync would resolve it blind.
#
# usage: tools/fork_delta_check.sh [base-ref]
#   Without an argument the base is the "Upstream base" commit that FORK_DELTA.md records, the last
#   upstream commit this history absorbed. Pass a ref to measure against anything else, such as the
#   tip of upstream right before a sync. "Three sources" in FORK_DELTA.md names the repositories.
#   Run from the repository root.
set -euo pipefail

BASE_REF="${1:-}"
BASE_FROM_DOC=0
fail=0

if [ -z "$BASE_REF" ]; then
  BASE_REF="$(sed -n 's/^- \*\*Upstream base:\*\* `\([0-9a-f]\{7,40\}\)`.*/\1/p' FORK_DELTA.md 2>/dev/null | head -n 1 || true)"
  if [ -z "$BASE_REF" ]; then
    echo "fork_delta_check: FORK_DELTA.md has no '**Upstream base:** \`<sha>\`' line. Run from the repository root or pass the base ref." >&2
    exit 2
  fi
  BASE_FROM_DOC=1
fi

if ! git rev-parse --verify --quiet "${BASE_REF}^{commit}" >/dev/null; then
  echo "fork_delta_check: unknown ref '${BASE_REF}'." >&2
  if [ "$BASE_FROM_DOC" -eq 1 ]; then
    echo "  The documented base is missing from this clone. Fetch the upstream named under Three sources in FORK_DELTA.md." >&2
  fi
  exit 2
fi

echo "== fork_delta_check against ${BASE_REF} =="

echo "-- Rule 1: no fork-owned migrations --"
while IFS= read -r f; do
  [ -z "$f" ] && continue
  if ! git cat-file -e "${BASE_REF}:${f}" 2>/dev/null; then
    echo "  VIOLATION: $f does not exist in ${BASE_REF}: a fork-owned numbered migration."
    echo "             Move the idempotent migration to data/migrations/ (bot_schema_version)."
    fail=1
  fi
done < <(git ls-files 'data-otservbr-global/migrations/*.lua')
[ "$fail" -eq 0 ] && echo "  OK: every migration file is upstream-owned."

echo "-- Rule 2: every fork-modified upstream file has a FORK_DELTA.md row --"
MB="$(git merge-base HEAD "${BASE_REF}" 2>/dev/null || true)"
if [ -z "$MB" ]; then
  echo "  VIOLATION: no merge-base between HEAD and ${BASE_REF}."
  fail=1
elif [ "$BASE_FROM_DOC" -eq 1 ] && [ "$MB" != "$(git rev-parse "${BASE_REF}^{commit}")" ]; then
  echo "  VIOLATION: the documented base ${BASE_REF} is not an ancestor of HEAD (merge-base ${MB:0:9})."
  echo "             The delta cannot be measured against the base FORK_DELTA.md records."
  fail=1
elif [ ! -f FORK_DELTA.md ]; then
  echo "  VIOLATION: FORK_DELTA.md is missing."
  fail=1
else
  missing=0
  while IFS= read -r f; do
    [ -z "$f" ] && continue
    if ! grep -qF "\`$f\`" FORK_DELTA.md; then
      echo "  UNDOCUMENTED: $f (add a row to FORK_DELTA.md)"
      missing=1
    fi
  done < <(git diff --diff-filter=M --name-only "$MB" HEAD)
  if [ "$missing" -eq 0 ]; then
    echo "  OK: every modified upstream file (base ${MB:0:9}) has a row."
  else
    fail=1
  fi
fi

echo "== done (exit $fail) =="
exit "$fail"
