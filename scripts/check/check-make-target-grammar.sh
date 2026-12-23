#!/bin/bash
# Hard guard: every Make target name follows the grammar.
#
#   <verb>-<subject>    the rule. Verbs come from MAKE_TARGET_VERBS, so the
#                       grammar and the sections of `make help-all` share one
#                       list.
#   <verb>              a bare verb is always legal (test, bench, check, ...):
#                       it is the aggregate of its family.
#   UNPREFIXED_TARGETS  the two names that stand alone, `all` and `gl-repl`.
#
# There is no grandfather list on purpose. The one this replaced exempted 55 of
# the 101 non-guard targets, which is how a passing guard coexisted with a help
# page whose largest section was "general".
#
# What this cannot check is the `show-` exit contract - that findings are not
# violations, while a report that cannot be produced still exits non-zero.
# That stays a review rule; see docs/plans/partial/makefile-target-conventions.md.
#
# Universe: SOURCE declarations carrying a `## ` doc (which is every public
# target - check-make-target-documented enforces that). internal-* carries
# none. Pattern rules (`help-%`), FORCE and dot-targets are outside the scraped
# name class, and scripts/make-renamed.mk holds old spellings, not targets.

set -euo pipefail
cd "$(git rev-parse --show-toplevel)"

: "${MAKE_TARGET_VERBS:?run this through 'make check-make-target-grammar'}"
: "${UNPREFIXED_TARGETS:?run this through 'make check-make-target-grammar'}"

documented=$(awk -F: '/^[a-zA-Z0-9_.-]+:.*## / {print $1}' Makefile | sort -u)

in_list() {
    local name=$1 entry
    for entry in $2; do [ "$name" = "$entry" ] && return 0; done
    return 1
}

fail=0

ungrammatical=""
for t in $documented; do
    in_list "${t%%-*}" "$MAKE_TARGET_VERBS" && continue
    in_list "$t" "$UNPREFIXED_TARGETS" && continue
    ungrammatical="${ungrammatical}  ${t}"$'\n'
done
if [ -n "$ungrammatical" ]; then
    printf 'Make target names outside the grammar:\n%s' "$ungrammatical" >&2
    printf '\nA target name is <verb>-<subject>, with the verb one of:\n  %s\n' "$MAKE_TARGET_VERBS" >&2
    printf 'A target that builds an artifact is build-<artifact>.\n' >&2
    fail=1
fi

for t in $UNPREFIXED_TARGETS; do
    in_list "$t" "$documented" && continue
    printf 'UNPREFIXED_TARGETS names %s, which is not a documented target.\n' "$t" >&2
    fail=1
done

[ "$fail" -eq 0 ] || exit 1

printf 'OK: %s Make targets follow the grammar (%s stand alone: %s).\n' \
    "$(printf '%s\n' $documented | wc -l | tr -d ' ')" \
    "$(printf '%s\n' $UNPREFIXED_TARGETS | wc -l | tr -d ' ')" "$UNPREFIXED_TARGETS"
