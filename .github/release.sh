#!/bin/sh
# Releases the current version (kVersion in include/conforma/common.hpp) if it has no GitHub release yet: the tag
# v<version> on this commit and a release titled "Conforma <version>" whose notes are that version's section of
# CHANGELOG.md. The release job in .github/workflows/ci.yml runs it after a push to the default branch passes every
# docker target; with --plan it only prints what it would do (the release-plan job, on pull requests). Needs gh with
# GH_TOKEN; everything goes through the REST API (a release made there makes its tag), so nothing is pushed;
# {owner}/{repo} is this checkout's repository (or GH_REPO).
#
#   sh .github/release.sh [--plan] [file ...]
#
# The files are what the release carries besides the source: what `docker build --target dist` built
# (conforma-<version>-linux-x86_64.tar.gz and its .sha256). They go only to a release whose tag is on this commit,
# because this commit is what they were built from.
#
# Running it again changes nothing that is already there: a version that has a release is not released again; a
# release that lacks one of the files gets it; one that holds it is left alone. A file of the same name with other
# contents, or one whose upload did not end, stops the script: nothing is replaced or deleted here.
# tests/release.sh runs this script against a stand-in for gh.
#
# To release: change the version in include/conforma/common.hpp and in CMakeLists.txt, and write a section
# "## <version>" at the top of CHANGELOG.md, in a pull request. Once it is merged and green, it is released.
set -eu
plan=false
if [ "${1:-}" = "--plan" ]; then plan=true; shift; fi
version=$(sed -n 's/^inline constexpr const char\* kVersion = "\([0-9][0-9]*\.[0-9][0-9]*\.[0-9][0-9]*\)";.*/\1/p' include/conforma/common.hpp)
[ -n "$version" ] || { echo "release: no kVersion = \"x.y.z\" in include/conforma/common.hpp"; exit 1; }
built=$(sed -n 's/^project(conforma VERSION \([0-9][0-9.]*\) .*/\1/p' CMakeLists.txt)
[ "$built" = "$version" ] || { echo "release: CMakeLists.txt says ${built:-nothing}, include/conforma/common.hpp says $version"; exit 1; }
notes=$(mktemp)
errors=$(mktemp)
trap 'rm -f "$notes" "$errors"' EXIT
# The notes: the lines under "## <version>" up to the next "## ".
awk -v want="## $version" '$0 == want { on = 1; next } /^## / { on = 0 } on' CHANGELOG.md > "$notes"
grep -q '[^[:space:]]' "$notes" || { echo "release: CHANGELOG.md has no section \"## $version\""; exit 1; }
# The files are looked at before GitHub is asked anything, so that no release is made without a file it was to
# carry: each is there and is named for this version, and a .sha256 holds the checksum of the file it is named after.
for file in "$@"; do
  [ -f "$file" ] && [ -s "$file" ] || { echo "release: there is no file $file to attach"; exit 1; }
  name=$(basename "$file")
  case "$name" in
    "conforma-$version-"*) ;;
    *) echo "release: $file is not a file of version $version"; exit 1 ;;
  esac
  case "$name" in
    *.sha256)
      (cd "$(dirname "$file")" && [ "$(cut -d' ' -f3 "$name")" = "${name%.sha256}" ] && sha256sum -c --status "$name") \
        || { echo "release: $file does not hold the checksum of ${name%.sha256} beside it"; exit 1; } ;;
  esac
done
# 0 with the answer in $out if the API path exists, 1 if GitHub answers 404; any other answer stops the script.
ask() {
  if out=$(gh api "repos/{owner}/{repo}/$1" --jq "$2" 2> "$errors"); then return 0; fi
  if grep -q "HTTP 404" "$errors"; then return 1; fi
  echo "release: cannot read $1: $(cat "$errors")"
  exit 1
}
# look <file>: what the release holds under the file's name - nothing ($held is empty) or the same file. Anything
# else under that name stops the script.
look() {
  name=$(basename "$1")
  held=$(printf '%s\n' "$assets" | awk -v name="$name" '$1 == name { print $2, $3; exit }')
  sum=$(sha256sum < "$1" | cut -d' ' -f1)
  case "$held" in
    "" | "uploaded sha256:$sum") ;;
    "uploaded none") ;;  # GitHub kept no checksum of it: the name is all there is to compare
    "uploaded "*)
      echo "v$version: holds a $name with other contents (${held#uploaded }, here sha256:$sum): nothing is attached"
      exit 1 ;;
    *)
      echo "v$version: the upload of $name did not end (its state is \"${held%% *}\"): delete that file from the release and run this again"
      exit 1 ;;
  esac
}
# send <file>: gives the release the file if it holds none of that name; with --plan, says so instead.
send() {
  look "$1"
  if [ -n "$held" ]; then
    echo "v$version: holds $name already"
  elif $plan; then
    echo "v$version: would get $name ($(wc -c < "$1" | tr -d ' ') bytes, sha256 $sum)"
  else
    url=$(gh api -X POST "$upload?name=$name" -H "Content-Type: application/octet-stream" --input "$1" --jq .browser_download_url)
    echo "v$version: attached $url"
  fi
}
head=$(git rev-parse HEAD)
echo "release: version $version, this commit $head"
# The commit the tag is on, if there is a tag: a release takes an existing tag as it is.
if ask "git/ref/tags/v$version" .object.sha; then
  tagged=$(gh api "repos/{owner}/{repo}/commits/tags/v$version" --jq .sha)
  at="" where="its existing tag"
else
  tagged=$head at=$head where="this commit $head"
fi
# What the release has: the address its files are sent to, then a line "name state checksum" for each file.
if ask "releases/tags/v$version" '.upload_url, (.assets[] | "\(.name) \(.state) \(.digest // "none")")'; then
  if [ $# -eq 0 ]; then echo "v$version: released already"; exit 0; fi
  if [ "$tagged" != "$head" ]; then
    echo "v$version: released already, from commit $tagged: the files built from this commit are not attached"
    exit 0
  fi
  echo "v$version: released already, from this commit"
  upload=$(printf '%s\n' "$out" | sed -n 1p)
  assets=$(printf '%s\n' "$out" | sed 1d)
else
  if $plan; then
    echo "v$version: would be released on $where once this is on the default branch and green, with these notes:"
    cat "$notes"
    upload=""
  else
    out=$(gh api -X POST "repos/{owner}/{repo}/releases" -f tag_name="v$version" ${at:+-f target_commitish="$at"} \
      -f name="Conforma $version" -F body=@"$notes" -f make_latest=true --jq '.html_url, .upload_url')
    echo "v$version: released on $where: $(printf '%s\n' "$out" | sed -n 1p)"
    upload=$(printf '%s\n' "$out" | sed -n 2p)
  fi
  if [ $# -eq 0 ]; then exit 0; fi
  if [ "$tagged" != "$head" ]; then
    echo "v$version: its tag is on commit $tagged: the files built from this commit are not attached"
    exit 0
  fi
  assets=""
fi
upload=${upload%\{*}  # GitHub gives a template: .../assets{?name,label}
for file in "$@"; do look "$file"; done  # every file, before the first is sent
# The checksums go last: a release never shows a checksum without the file it is of.
for file in "$@"; do case "$file" in *.sha256) ;; *) send "$file" ;; esac; done
for file in "$@"; do case "$file" in *.sha256) send "$file" ;; esac; done
