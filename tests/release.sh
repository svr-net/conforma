#!/bin/sh
# Runs .github/release.sh against a stand-in for gh, with the files a release carries: what it asks GitHub, what
# it sends and in which order, what it leaves alone when it is run again, and what stops it before anything is
# sent. The Dockerfile runs it (target dist) with the tarball that target built; its output is written to
# release.txt.
#
# The stand-in keeps a release as release.sh reads it - a line "draft immutable id commit", the address files are
# sent to, then a line "name state checksum" per file - and answers each `gh api` call with what gh prints for the
# script's --jq expression. Like GitHub, it finds a draft only in the list of releases, not by its tag, makes the tag
# of a draft when the draft is published, and, when the repository's releases are immutable, refuses a file sent to
# a published release ("Cannot upload assets to an immutable release", HTTP 422). What GitHub itself answers is not
# tested here.
#
#   tests/release.sh <the repository> <conforma-<version>-linux-x86_64.tar.gz> <its .sha256>
set -u
root=$1
tarball=$2
checksum=$3
tmp=$(mktemp -d)
state=$tmp/github
failures=0
checks=0
head=1111111111111111111111111111111111111111
other=2222222222222222222222222222222222222222
api='repos/{owner}/{repo}'
address=https://uploads.github.test/releases/1/assets

mkdir "$tmp/bin"
cat > "$tmp/bin/git" << 'EOF'
#!/bin/sh
# `git rev-parse HEAD`: the commit the stand-in says this checkout is on.
cat "$GH_STUB/head"
EOF
cat > "$tmp/bin/gh" << 'EOF'
#!/bin/sh
# `gh api`, answered from the files of $GH_STUB: tag (the commit of the version's tag), release (a line "draft
# immutable id commit", the address files are sent to, then one line per file it holds), immutable (a published
# release takes no files), down (GitHub answers 500), refuse (a file name whose upload fails). Every call is written
# to calls, every call that changes something to writes.
echo "$*" >> "$GH_STUB/calls"
[ "${1:-}" = api ] || { echo "gh stand-in: only api is known" >&2; exit 2; }
shift
method=GET path="" input="" type="" target="" draft=""
while [ $# -gt 0 ]; do
  case "$1" in
    -X) method=$2; shift ;;
    -H) type=$2; shift ;;
    --jq) shift ;;
    --input) input=$2; shift ;;
    -f | -F)
      case "$2" in
        target_commitish=*) target=${2#target_commitish=} ;;
        draft=*) draft=${2#draft=} ;;
        body=@*) [ -s "${2#body=@}" ] || { echo "gh stand-in: a release without notes" >&2; exit 2; } ;;
      esac
      shift ;;
    *) path=$1 ;;
  esac
  shift
done
not_found() {
  echo '{"message":"Not Found","status":"404"}'
  echo "gh: Not Found (HTTP 404)" >&2
  exit 1
}
api='repos/{owner}/{repo}'
# is_draft: the release is there and not published.
is_draft() { [ -f "$GH_STUB/release" ] && [ "$(sed -n 1p "$GH_STUB/release" | cut -d' ' -f1)" = true ]; }
immutable=false
[ -f "$GH_STUB/immutable" ] && immutable=true
case "$method $path" in
  "GET $api/git/ref/tags/v"* | "GET $api/commits/tags/v"*)
    [ -f "$GH_STUB/tag" ] || not_found
    cat "$GH_STUB/tag" ;;
  "GET $api/releases/tags/v"*)
    if [ -f "$GH_STUB/down" ]; then echo "gh: Server Error (HTTP 500)" >&2; exit 1; fi
    [ -f "$GH_STUB/release" ] || not_found
    if is_draft; then not_found; fi  # a draft has no tag yet
    cat "$GH_STUB/release" ;;
  "GET $api/releases?per_page=100")
    if is_draft; then sed -n 1p "$GH_STUB/release" | cut -d' ' -f3; fi ;;
  "GET $api/releases/1")
    [ -f "$GH_STUB/release" ] || not_found
    cat "$GH_STUB/release" ;;
  "POST $api/releases")
    echo "$method $path${target:+ target_commitish=$target}${draft:+ draft=$draft}" >> "$GH_STUB/writes"
    if [ -f "$GH_STUB/release" ]; then echo "gh: Validation Failed (HTTP 422)" >&2; exit 1; fi
    if [ ! -f "$GH_STUB/tag" ]; then [ -n "$target" ] || { echo "gh stand-in: a new tag needs a commit" >&2; exit 2; }; fi
    if [ "$draft" = true ]; then
      echo "true false 1 ${target:-$(cat "$GH_STUB/tag")}" > "$GH_STUB/release"
      echo 'https://uploads.github.test/releases/1/assets{?name,label}' >> "$GH_STUB/release"
      echo 1
      echo 'https://uploads.github.test/releases/1/assets{?name,label}'
    else
      [ -f "$GH_STUB/tag" ] || echo "$target" > "$GH_STUB/tag"
      echo "false $immutable 1 ${target:-$(cat "$GH_STUB/tag")}" > "$GH_STUB/release"
      echo 'https://uploads.github.test/releases/1/assets{?name,label}' >> "$GH_STUB/release"
      echo "https://github.test/releases/tag/v"
    fi ;;
  "PATCH $api/releases/1")
    echo "$method $path" >> "$GH_STUB/writes"
    is_draft || { echo "gh: Validation Failed (HTTP 422)" >&2; exit 1; }
    [ "$draft" = false ] || { echo "gh stand-in: a draft is published with draft=false" >&2; exit 2; }
    read -r _ _ id commit < "$GH_STUB/release"
    [ -f "$GH_STUB/tag" ] || echo "$commit" > "$GH_STUB/tag"
    { echo "false $immutable $id $commit"; sed 1d "$GH_STUB/release"; } > "$GH_STUB/next"
    mv "$GH_STUB/next" "$GH_STUB/release"
    echo "https://github.test/releases/tag/v" ;;
  "POST https://uploads.github.test/releases/1/assets?name="*)
    name=${path##*name=}
    echo "$method $path" >> "$GH_STUB/writes"
    if [ "$type" != "Content-Type: application/octet-stream" ] || [ ! -f "$input" ] || [ "$(basename "$input")" != "$name" ]; then
      echo "gh stand-in: a file is sent as bytes, under its own name" >&2
      exit 2
    fi
    if [ -f "$GH_STUB/refuse" ] && [ "$(cat "$GH_STUB/refuse")" = "$name" ]; then echo "gh: Bad Gateway (HTTP 502)" >&2; exit 1; fi
    if [ "$immutable" = true ] && ! is_draft; then echo "gh: Cannot upload assets to an immutable release. (HTTP 422)" >&2; exit 1; fi
    if grep -q "^$name " "$GH_STUB/release"; then echo "gh: Validation Failed (HTTP 422)" >&2; exit 1; fi
    echo "$name uploaded sha256:$(sha256sum < "$input" | cut -d' ' -f1)" >> "$GH_STUB/release"
    echo "https://github.test/releases/download/v/$name" ;;
  *)
    echo "gh stand-in: a call release.sh is not known to make: $method $path" >&2
    exit 2 ;;
esac
EOF
chmod +x "$tmp/bin/git" "$tmp/bin/gh"

fail() {
  echo "FAIL  $*"
  failures=$((failures + 1))
}

ok() {
  echo "ok    $*"
  checks=$((checks + 1))
}

# github [immutable] [tag <commit>] [release <line>... | draft <commit> <line>...]: what GitHub has before a run;
# nothing if no arguments. immutable: the repository's releases take no files once published; release: a published
# release on the tag; draft: a release not published yet, whose tag is to be made on <commit>.
github() {
  rm -rf "$state"
  mkdir "$state"
  echo "$head" > "$state/head"
  : > "$state/calls"
  : > "$state/writes"
  immutable=false
  if [ "${1:-}" = immutable ]; then : > "$state/immutable"; immutable=true; shift; fi
  if [ "${1:-}" = tag ]; then echo "$2" > "$state/tag"; shift 2; fi
  case "${1:-}" in
    release) shift; echo "false $immutable 1 $(cat "$state/tag")" > "$state/release" ;;
    draft) echo "true false 1 $2" > "$state/release"; shift 2 ;;
    *) return ;;
  esac
  echo "$address{?name,label}" >> "$state/release"
  for line in "$@"; do echo "$line" >> "$state/release"; done
}

# release <status> [arguments]: runs the script in the repository; its output is in $tmp/out.txt.
release() {
  want=$1
  shift
  : > "$state/writes"
  (cd "$root" && PATH="$tmp/bin:$PATH" GH_STUB="$state" sh .github/release.sh "$@") > "$tmp/out.txt" 2>&1
  status=$?
  [ "$status" -eq "$want" ] || { fail "$what: the status was $status, not $want"; sed 's/^/      /' "$tmp/out.txt"; }
}

# says <text>: the script printed it.
says() {
  grep -qF -- "$1" "$tmp/out.txt" || { fail "$what: no \"$1\" in the output"; sed 's/^/      /' "$tmp/out.txt"; }
}

# wrote [line...]: the calls of the last run that change something, in order; none if no arguments.
wrote() {
  : > "$tmp/want.txt"
  for line in "$@"; do echo "$line" >> "$tmp/want.txt"; done
  cmp -s "$tmp/want.txt" "$state/writes" || { fail "$what: it sent something else"; sed 's/^/      /' "$state/writes"; }
}

# asked_nothing: GitHub was not called at all.
asked_nothing() {
  [ ! -s "$state/calls" ] || { fail "$what: GitHub was asked before the files were looked at"; sed 's/^/      /' "$state/calls"; }
}

# check <what>: opens a check; done_check closes it and counts it if nothing in it failed.
check() {
  what=$1
  before=$failures
}

done_check() {
  [ "$failures" -ne "$before" ] || ok "$what"
}

name=$(basename "$tarball")
sumname=$(basename "$checksum")
sum=sha256:$(sha256sum < "$tarball" | cut -d' ' -f1)
make="POST $api/releases target_commitish=$head"
draft="POST $api/releases target_commitish=$head draft=true"
publish="PATCH $api/releases/1"
send_tarball="POST $address?name=$name"
send_checksum="POST $address?name=$sumname"

check "--plan, a version with no release: the plan and nothing sent"
github
release 0 --plan
says "would be released on this commit $head"
wrote
done_check

check "--plan with the files: says which the release would get"
github
release 0 --plan "$tarball" "$checksum"
says "would get $name ($(wc -c < "$tarball" | tr -d ' ') bytes, $(echo "$sum" | tr ':' ' '))"
says "would get $sumname"
wrote
done_check

check "--plan with a file that is not there fails, before GitHub is asked"
github
release 1 --plan "$tarball" "$tmp/nowhere/$sumname"
says "there is no file $tmp/nowhere/$sumname to attach"
asked_nothing
done_check

check "a file that is not there: no release is made"
github
release 1 "$tmp/nowhere/$name" "$checksum"
says "there is no file $tmp/nowhere/$name to attach"
asked_nothing
done_check

check "a new version: a draft, the tarball, its checksum, then the draft is published"
github
release 0 "$checksum" "$tarball"
says "a draft on this commit $head, published once it holds the files"
says "attached https://github.test/releases/download/v/$name"
says "attached https://github.test/releases/download/v/$sumname"
says "released on this commit $head: https://github.test/releases/tag/v"
wrote "$draft" "$send_tarball" "$send_checksum" "$publish"
done_check

check "run again: nothing is sent"
release 0 "$tarball" "$checksum"
says "released already, from this commit"
says "holds $name already"
says "holds $sumname already"
wrote
done_check

check "a release that lacks the checksum gets it, and only it"
github tag "$head" release "$name uploaded $sum"
release 0 "$tarball" "$checksum"
says "holds $name already"
says "attached https://github.test/releases/download/v/$sumname"
wrote "$send_checksum"
done_check

check "a release with no files gets both"
github tag "$head" release
release 0 "$tarball" "$checksum"
wrote "$send_tarball" "$send_checksum"
done_check

check "--plan for a release that lacks a file: says which, sends nothing"
github tag "$head" release "$name uploaded $sum"
release 0 --plan "$tarball" "$checksum"
says "holds $name already"
says "would get $sumname"
wrote
done_check

check "an upload that fails stops the script, and the draft is not published"
github
echo "$sumname" > "$state/refuse"
release 1 "$tarball" "$checksum"
says "HTTP 502"
wrote "$draft" "$send_tarball" "$send_checksum"
done_check

check "and the run after it finds the draft, sends what is missing and publishes it"
rm "$state/refuse"
release 0 "$tarball" "$checksum"
says "a draft on this commit, not published yet"
says "holds $name already"
says "released on this commit $head"
wrote "$send_checksum" "$publish"
done_check

check "immutable releases: a new version gets its files as a draft, then is published"
github immutable
release 0 "$tarball" "$checksum"
wrote "$draft" "$send_tarball" "$send_checksum" "$publish"
release 0 "$tarball" "$checksum"
says "holds $name already"
says "holds $sumname already"
wrote
done_check

check "immutable releases: one published without a file is said and left as it is"
github immutable tag "$head" release "$name uploaded $sum"
release 0 "$tarball" "$checksum"
says "published without $sumname, and a published release here is immutable"
wrote
release 0 --plan "$tarball" "$checksum"
says "published without $sumname"
wrote
done_check

check "the stand-in refuses a file sent to a published immutable release, as GitHub does"
github immutable tag "$head" release
(PATH="$tmp/bin:$PATH" GH_STUB="$state" gh api -X POST "$address?name=$name" -H "Content-Type: application/octet-stream" --input "$tarball") > "$tmp/out.txt" 2>&1 \
  && fail "$what: the upload was taken"
says "Cannot upload assets to an immutable release"
done_check

check "a draft that holds the files is published, nothing else is sent"
github draft "$head" "$name uploaded $sum" "$sumname uploaded sha256:$(sha256sum < "$checksum" | cut -d' ' -f1)"
release 0 "$tarball" "$checksum"
says "holds $name already"
says "holds $sumname already"
wrote "$publish"
done_check

check "--plan for a draft that lacks the checksum: says it would get it and be published, sends nothing"
github draft "$head" "$name uploaded $sum"
release 0 --plan "$tarball" "$checksum"
says "would get $sumname"
says "the draft would then be published"
wrote
done_check

check "a draft made from another commit stops the script, nothing sent"
github draft "$other"
release 1 "$tarball" "$checksum"
says "a draft of it, from commit $other, is not published"
wrote
done_check

check "a release made from another commit keeps its files as they are"
github tag "$other" release
release 0 "$tarball" "$checksum"
says "released already, from commit $other: the files built from this commit are not attached"
wrote
release 0 --plan "$tarball" "$checksum"
says "released already, from commit $other: the files built from this commit are not attached"
wrote
done_check

check "a tag on another commit: the release is made on it, without the files of this commit"
github tag "$other"
release 0 "$tarball" "$checksum"
says "released on its existing tag"
says "its tag is on commit $other: the files built from this commit are not attached"
wrote "POST $api/releases"
done_check

check "a file of that name with other contents: nothing is sent"
github tag "$head" release "$name uploaded sha256:0000"
release 1 "$tarball" "$checksum"
says "holds a $name with other contents (sha256:0000, here $sum): nothing is attached"
wrote
done_check

check "a checksum with other contents: the tarball is not sent either"
github tag "$head" release "$sumname uploaded sha256:0000"
release 1 "$tarball" "$checksum"
says "holds a $sumname with other contents"
wrote
done_check

check "an upload that did not end is reported, not replaced"
github tag "$head" release "$name open none"
release 1 "$tarball" "$checksum"
says "the upload of $name did not end (its state is \"open\")"
wrote
done_check

check "a file GitHub kept no checksum of is taken as there"
github tag "$head" release "$name uploaded none"
release 0 "$tarball" "$checksum"
says "holds $name already"
wrote "$send_checksum"
done_check

check "a file of another version is refused, before GitHub is asked"
github
mkdir "$tmp/old"
cp "$tarball" "$tmp/old/conforma-0.0.0-linux-x86_64.tar.gz"
release 1 "$tmp/old/conforma-0.0.0-linux-x86_64.tar.gz"
says "is not a file of version"
asked_nothing
done_check

check "a checksum that is not the tarball's is refused, before GitHub is asked"
github
mkdir "$tmp/wrong"
cp "$tarball" "$tmp/wrong/$name"
echo "$(echo other | sha256sum | cut -d' ' -f1)  $name" > "$tmp/wrong/$sumname"
release 1 "$tmp/wrong/$name" "$tmp/wrong/$sumname"
says "does not hold the checksum of $name beside it"
asked_nothing
done_check

check "a checksum without its tarball is refused"
github
mkdir "$tmp/alone"
cp "$checksum" "$tmp/alone/$sumname"
release 1 "$tmp/alone/$sumname"
says "does not hold the checksum of $name beside it"
asked_nothing
done_check

check "no files, a version with no release: the release alone, as before"
github
release 0
says "released on this commit $head"
wrote "$make"
done_check

check "no files, a version that is released: nothing"
release 0
says "released already"
wrote
done_check

check "an answer that is neither the release nor \"not found\" stops the script"
github
: > "$state/down"
release 1 "$tarball" "$checksum"
says "cannot read releases/tags/v"
says "HTTP 500"
wrote
done_check

rm -rf "$tmp"
if [ "$failures" -ne 0 ]; then
  echo "$failures release-script check(s) failed"
  exit 1
fi
echo "all release-script checks passed ($checks checks)"
