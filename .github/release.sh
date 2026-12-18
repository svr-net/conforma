#!/bin/sh
# Releases the current version (kVersion in include/conforma/common.hpp) if it has no GitHub release yet: the tag
# v<version> on this commit and a release titled "Conforma <version>" whose notes are that version's section of
# CHANGELOG.md. A version that already has a release is left alone, so running it again changes nothing. The release
# job in .github/workflows/ci.yml runs it after a push to the default branch passes every docker target; with --plan
# it only prints what it would do (the release-plan job, on pull requests). Needs gh with GH_TOKEN; everything goes
# through the REST API (a release made there makes its tag), so nothing is pushed; {owner}/{repo} is this checkout's
# repository (or GH_REPO).
#
# To release: change the version in include/conforma/common.hpp and in CMakeLists.txt, and write a section
# "## <version>" at the top of CHANGELOG.md, in a pull request. Once it is merged and green, it is released.
set -eu
plan=false
[ "${1:-}" = "--plan" ] && plan=true
version=$(sed -n 's/^inline constexpr const char\* kVersion = "\([0-9][0-9]*\.[0-9][0-9]*\.[0-9][0-9]*\)";.*/\1/p' include/conforma/common.hpp)
[ -n "$version" ] || { echo "release: no kVersion = \"x.y.z\" in include/conforma/common.hpp"; exit 1; }
built=$(sed -n 's/^project(conforma VERSION \([0-9][0-9.]*\) .*/\1/p' CMakeLists.txt)
[ "$built" = "$version" ] || { echo "release: CMakeLists.txt says ${built:-nothing}, include/conforma/common.hpp says $version"; exit 1; }
# The notes: the lines under "## <version>" up to the next "## ".
notes=$(mktemp)
awk -v want="## $version" '$0 == want { on = 1; next } /^## / { on = 0 } on' CHANGELOG.md > "$notes"
grep -q '[^[:space:]]' "$notes" || { echo "release: CHANGELOG.md has no section \"## $version\""; exit 1; }
# 0 if the API path exists, 1 if GitHub answers 404; any other answer stops the script.
exists() {
  if out=$(gh api "repos/{owner}/{repo}/$1" --jq .url 2>&1); then return 0; fi
  case "$out" in *"HTTP 404"*) return 1 ;; esac
  echo "release: cannot read $1: $out"
  exit 1
}
head=$(git rev-parse HEAD)
echo "release: version $version, this commit $head"
if exists "releases/tags/v$version"; then echo "v$version: released already"; exit 0; fi
if exists "git/ref/tags/v$version"; then at="" where="its existing tag"; else at=$head where="this commit $head"; fi
if $plan; then
  echo "v$version: would be released on $where once this is on the default branch and green, with these notes:"
  cat "$notes"
  exit 0
fi
url=$(gh api -X POST "repos/{owner}/{repo}/releases" -f tag_name="v$version" ${at:+-f target_commitish="$at"} \
  -f name="Conforma $version" -F body=@"$notes" -f make_latest=true --jq .html_url)
echo "v$version: released on $where: $url"
