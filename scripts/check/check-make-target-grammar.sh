#!/bin/bash
# Hard guard: every Make target name follows the grammar.
#
#   <verb>-<subject>    the rule. Verbs come from MAKE_TARGET_VERBS, so the
#                       grammar and the sections of `make help-all` share one
#                       list.
#   <verb>              a bare verb is always legal (test, bench, check, ...):
#                       it is the aggregate of its family.
#   check-<area>-<rule> every guard, with the area from MAKE_CHECK_AREAS. That is
#                       what lets `make check-<area>` find an area's guards.
#                       check-ownership is the one aggregate that spans areas.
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
: "${MAKE_CHECK_AREAS:?run this through 'make check-make-target-grammar'}"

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

areas_used=""
no_area=""
for t in $documented; do
    case $t in
        check-ownership) continue ;;
        check-*-*) area=${t#check-}; area=${area%%-*} ;;
        check-*) area="" ;;
        *) continue ;;
    esac
    if [ -n "$area" ] && in_list "$area" "$MAKE_CHECK_AREAS"; then
        areas_used="$areas_used $area"
    else
        no_area="${no_area}  ${t}"$'\n'
    fi
done
if [ -n "$no_area" ]; then
    printf 'Guards that are not check-<area>-<rule>:\n%s' "$no_area" >&2
    printf '\nThe area is one of:\n  %s\n' "$MAKE_CHECK_AREAS" >&2
    fail=1
fi

# An area with no guards would make `make check-<area>` pass having run nothing.
for area in $MAKE_CHECK_AREAS; do
    in_list "$area" "$areas_used" && continue
    printf 'MAKE_CHECK_AREAS names %s, but no check-%s-* target exists.\n' "$area" "$area" >&2
    fail=1
done

for t in $UNPREFIXED_TARGETS; do
    in_list "$t" "$documented" && continue
    printf 'UNPREFIXED_TARGETS names %s, which is not a documented target.\n' "$t" >&2
    fail=1
done

[ "$fail" -eq 0 ] || exit 1

printf 'OK: %s Make targets follow the grammar (%s stand alone: %s).\n' \
    "$(printf '%s\n' $documented | wc -l | tr -d ' ')" \
    "$(printf '%s\n' $UNPREFIXED_TARGETS | wc -l | tr -d ' ')" "$UNPREFIXED_TARGETS"
