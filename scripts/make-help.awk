# Print the `## `-documented Make targets, for `make help-all` and
# `make help-<word>`.
#
#   verbs       MAKE_TARGET_VERBS: the sections, in this order. Every verb gets
#               one however few targets it has, so nothing falls into a
#               leftover bucket.
#   unprefixed  UNPREFIXED_TARGETS: the names with no verb. They build things,
#               so they print under build-*.
#   word        when set, print only the targets with this word somewhere in
#               their name. `test` gives a family; `web` gives everything that
#               touches the web build, whichever verb it is under.
#   areas       MAKE_CHECK_AREAS, given with word=check: one section per
#               check-<area> instead of a single list of every guard.
#
# Without `word` the check-* guards are left out: there are more of them than
# of everything else, and `make help-check` lists them.
#
# Universe: source declarations. The generated test-<name> targets are
# invisible here (they exist only once Make has evaluated the file); help-all
# says so in its epilogue rather than pretending to list them.

BEGIN {
    FS = ":.*## "
    nv = split(verbs, verb, " ")
    n_un = split(unprefixed, u, " ")
    for (i = 1; i <= n_un; i++) section[u[i]] = "build"
    if (areas != "") {
        # check and check-ownership span areas; they stay under check-*.
        split(areas, area, " ")
        nv = 1; verb[1] = "check"
        for (i = 1; i in area; i++) verb[++nv] = "check-" area[i]
    }
}

/^[a-zA-Z0-9_.-]+:.*## / {
    name = $1
    if (name in desc) next          # first `## ` wins; a second one is a guard failure
    if (word == "" && name ~ /^check-/) next
    if (word != "" && index("-" name "-", "-" word "-") == 0) next
    desc[name] = $2
    names[++n] = name
    if (!(name in section)) {
        fam = name
        if (areas != "" && split(name, part, "-") > 2) fam = part[1] "-" part[2]
        else sub(/-.*$/, "", fam)
        section[name] = fam
    }
    members[section[name]]++
    if (length(name) > width) width = length(name)
}

function isort(a, len,   i, j, tmp) {
    for (i = 2; i <= len; i++) {
        tmp = a[i]
        for (j = i - 1; j >= 1 && a[j] > tmp; j--) a[j + 1] = a[j]
        a[j + 1] = tmp
    }
}

END {
    if (n == 0) {
        printf "  (no target has the word \"%s\" in its name; make help-all lists them)\n", word
        exit
    }
    isort(names, n)
    for (k = 1; k <= nv; k++) {
        if (!(verb[k] in members)) continue
        printf "\033[1m%s-*\033[0m\n", verb[k]
        for (i = 1; i <= n; i++)
            if (section[names[i]] == verb[k]) printf "  %-*s  %s\n", width, names[i], desc[names[i]]
        printf "\n"
    }
}
