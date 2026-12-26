#!/bin/sh
# The website (site/) against the language: every program the pages show is a file of
# site/examples/, run here by the interpreter, and every block of code or output on a page
# is compared with its file byte for byte, so the site cannot say what the language does
# not do. The Dockerfile's test target runs it; its output is written to site.txt.
#
#   tests/site.sh <absolute path of conforma> <absolute path of site/> [<absolute path of src/>]
#
# Given src/, it also checks site/reference.html, the page of every function: it has an
# entry (<dt id="...">) for each name the checker takes as a built-in function (src/typecheck.cpp),
# each method of ParMap, ParSet and ParIndex, each gate (src/quantum.cpp) and each function of
# the library (`conforma lib`), and no entry for anything else.
#
# What a file of site/examples/ asks for, by the files beside it:
#   NAME.conforma               the program
#   NAME.out                    `conforma run NAME.conforma` prints this (in a directory of its
#                               own, so what a program writes goes nowhere else)
#   NAME.out2                   a second run in the same directory prints this (state kept)
#   NAME.args                   the program's arguments, on one line
#   NAME.status                 the exit status of the run (0 when there is no such file)
#   NAME.err                    what the run writes on standard error (the program named
#                               without its directory)
#   NAME.diag                   `conforma check NAME.conforma` rejects the program and says this
#   NAME.qasm                   `conforma export-qasm` writes this circuit
#   NAME.explain                `conforma explain` prints this trace
#   (no .out and no .diag)      `conforma check` accepts it: a program the pages show without
#                               running it (it calls C++, or needs a file it is given)
#
# What a page must hold:
#   <pre data-example="NAME"><code>...</code></pre>     the text of NAME.conforma
#   <pre data-output="FILE"><code>...</code></pre>      the text of FILE (NAME.out, NAME.diag, ...)
#   <pre data-lang="sh|c|cpp|js|html|text"><code>...    anything that is not Conforma
#   <pre data-fragment><code>...                        a piece of Conforma that is not a whole
#                                                       program (listed at the end of the run)
# The text between <code> and </code></pre>, with its entities read (&lt; &gt; &quot; &#39;
# &amp;), is compared. Every program and every output file is shown on some page, every
# internal link and anchor resolves, the menu is the same on every page and lists the open
# page's sections, and nothing is loaded from another site.
set -u
bin=$1
site=$2
src=${3:-}
examples=$site/examples
tmp=$(mktemp -d)
failures=0
programs=0
blocks=0
links=0

fail() {
  echo "FAIL  $*"
  failures=$((failures + 1))
}

# same <expected file> <actual file> <what>
same() {
  if cmp -s "$1" "$2"; then
    echo "ok    $3"
  else
    fail "$3"
    diff "$1" "$2" | head -n 20
  fi
}

# --- the programs -----------------------------------------------------------------------
for f in "$examples"/*.conforma; do
  name=$(basename "$f" .conforma)
  base=$examples/$name
  programs=$((programs + 1))
  if [ -f "$base.out" ]; then
    work=$(mktemp -d "$tmp/run-$name.XXXXXX")
    args=""
    if [ -f "$base.args" ]; then args=$(cat "$base.args"); fi
    # The arguments are split at spaces on purpose: each word is one argument.
    # shellcheck disable=SC2086
    (cd "$work" && "$bin" run "$f" $args > "$tmp/out.txt" 2> "$tmp/err.txt")
    status=$?
    expected_status=0
    if [ -f "$base.status" ]; then expected_status=$(cat "$base.status"); fi
    if [ "$status" -ne "$expected_status" ]; then
      fail "run $name: exit status $status, expected $expected_status"
      head -n 5 "$tmp/err.txt"
    fi
    same "$base.out" "$tmp/out.txt" "run $name"
    if [ -f "$base.err" ]; then
      # A diagnostic names the file as it was given: here by its whole path, on the page as
      # a person in the directory of the program would see it.
      sed "s|$examples/||g" "$tmp/err.txt" > "$tmp/err-named.txt"
      same "$base.err" "$tmp/err-named.txt" "run $name: standard error"
    elif [ -s "$tmp/err.txt" ] && [ "$expected_status" -eq 0 ]; then
      fail "run $name wrote on standard error: $(head -n 3 "$tmp/err.txt")"
    fi
    if [ -f "$base.out2" ]; then
      # shellcheck disable=SC2086
      (cd "$work" && "$bin" run "$f" $args > "$tmp/out.txt" 2> "$tmp/err.txt") || fail "run $name again: $(head -n 3 "$tmp/err.txt")"
      same "$base.out2" "$tmp/out.txt" "run $name again, in the same directory"
    fi
  elif [ ! -f "$base.diag" ]; then
    if "$bin" check "$f" > "$tmp/out.txt" 2>&1; then
      echo "ok    check $name (shown, not run)"
    else
      fail "check $name: $(head -n 5 "$tmp/out.txt")"
    fi
  fi
  if [ -f "$base.diag" ]; then
    if (cd "$examples" && "$bin" check "$name.conforma" > "$tmp/out.txt" 2>&1); then
      fail "check $name accepted a program it must reject"
    else
      same "$base.diag" "$tmp/out.txt" "check $name rejects it"
    fi
  fi
  if [ -f "$base.qasm" ]; then
    work=$(mktemp -d "$tmp/qasm-$name.XXXXXX")
    (cd "$work" && "$bin" export-qasm "$f" -o "$tmp/out.qasm" > /dev/null 2>&1) || fail "export-qasm $name"
    same "$base.qasm" "$tmp/out.qasm" "export-qasm $name"
  fi
  if [ -f "$base.explain" ]; then
    work=$(mktemp -d "$tmp/explain-$name.XXXXXX")
    (cd "$work" && "$bin" explain "$f" > "$tmp/out.txt" 2>&1) || fail "explain $name"
    same "$base.explain" "$tmp/out.txt" "explain $name"
  fi
done

# --- the pages --------------------------------------------------------------------------
# blocks <page> <directory>: writes each block of a page into <directory> as
# <kind>.<n>.<name> (kind: example, output or fragment) and lists them, one a line.
blocks() {
  awk -v dir="$2" '
    function start(line, kind,    rest, q, name) {
      rest = substr(line, index(line, "data-" kind "=\"") + length("data-" kind "=\""))
      q = index(rest, "\"")
      name = substr(rest, 1, q - 1)
      rest = substr(rest, q)
      if (substr(rest, 1, 8) != "\"><code>") { print "BAD " FILENAME ":" FNR ": <pre data-" kind "=\"" name "\"> is not followed by <code>"; return "" }
      n++
      file = dir "/" kind "." n "." name
      print kind " " file " " FNR
      return substr(rest, 9)
    }
    {
      line = $0
      if (!inside) {
        if (index(line, "<pre") == 0) next
        if (index(line, "<pre data-example=\"") > 0) line = start(line, "example")
        else if (index(line, "<pre data-output=\"") > 0) line = start(line, "output")
        else if (index(line, "<pre data-fragment><code>") > 0) {
          n++; file = dir "/fragment." n ".inline"; print "fragment " file " " FNR
          line = substr(line, index(line, "<pre data-fragment><code>") + 25)
        } else if (index(line, "<pre data-lang=\"") > 0) next
        else { print "BAD " FILENAME ":" FNR ": a <pre> with no data-example, data-output, data-lang or data-fragment"; next }
        if (file == "") next
        inside = 1
        printf "" > file
      }
      end = index(line, "</code></pre>")
      if (end > 0) {
        printf "%s", substr(line, 1, end - 1) > file
        close(file)
        inside = 0
        file = ""
        if (index(substr(line, end + 13), "<pre") > 0) print "BAD " FILENAME ":" FNR ": two <pre> on one line"
      } else {
        printf "%s\n", line > file
      }
    }
    END { if (inside) print "BAD " FILENAME ": a block that does not end with </code></pre>" }
  ' "$1"
}

unescape() {
  sed -e 's/&lt;/</g' -e 's/&gt;/>/g' -e 's/&quot;/"/g' -e "s/&#39;/'/g" -e 's/&amp;/\&/g' "$1"
}

: > "$tmp/shown.txt"
: > "$tmp/fragments.txt"
for page in "$site"/*.html; do
  pname=$(basename "$page")
  dir=$(mktemp -d "$tmp/page-$pname.XXXXXX")
  blocks "$page" "$dir" > "$tmp/blocks.txt"
  while read -r kind file line; do
    case $kind in
      BAD)
        fail "$file $line"
        continue
        ;;
    esac
    blocks=$((blocks + 1))
    name=${file##*/}
    name=${name#*.*.}
    unescape "$file" > "$file.text"
    case $kind in
      example)
        echo "$name.conforma" >> "$tmp/shown.txt"
        if [ -f "$examples/$name.conforma" ]; then
          same "$examples/$name.conforma" "$file.text" "$pname:$line shows $name.conforma"
        else
          fail "$pname:$line shows $name.conforma, which site/examples/ does not have"
        fi
        ;;
      output)
        echo "$name" >> "$tmp/shown.txt"
        if [ -f "$examples/$name" ]; then
          same "$examples/$name" "$file.text" "$pname:$line shows $name"
        else
          fail "$pname:$line shows $name, which site/examples/ does not have"
        fi
        ;;
      fragment)
        echo "$pname:$line: $(head -n 1 "$file.text")" >> "$tmp/fragments.txt"
        ;;
    esac
  done < "$tmp/blocks.txt"
done

# Every program and every output is on a page.
for f in "$examples"/*.conforma "$examples"/*.out "$examples"/*.out2 "$examples"/*.err "$examples"/*.diag "$examples"/*.qasm "$examples"/*.explain; do
  [ -f "$f" ] || continue
  name=$(basename "$f")
  grep -qxF "$name" "$tmp/shown.txt" || fail "no page shows site/examples/$name"
done

# --- links ------------------------------------------------------------------------------
# Every href and src that stays on the site names a file of it, and an anchor an id of that
# file; nothing (a script, a style, a font, an image) is loaded from anywhere else.
for page in "$site"/*.html; do
  pname=$(basename "$page")
  # Only the tags of the page count, not text that shows a tag (that is escaped: &lt;).
  grep -oE '<[a-zA-Z][^>]*>' "$page" > "$tmp/tags.txt"
  if grep -Eq '(src|srcset)="(https?:)?//|<link[^>]*href="(https?:)?//|url\((https?:)?//|@import' "$tmp/tags.txt" ||
    grep -Eq '@import|url\((https?:)?//' "$page"; then
    fail "$pname loads something from another site"
  fi
  grep -oE ' (href|src)="[^"]*"' "$tmp/tags.txt" | sed -e 's/^ [a-z]*="//' -e 's/"$//' | sort -u > "$tmp/links.txt"
  while read -r link; do
    case $link in
      http://* | https://* | mailto:*) continue ;;
    esac
    links=$((links + 1))
    target=${link%%#*}
    anchor=""
    case $link in
      *'#'*) anchor=${link#*#} ;;
    esac
    if [ -z "$target" ]; then
      target_file=$page
    else
      target_file=$site/$target
    fi
    if [ ! -f "$target_file" ]; then
      fail "$pname links to $link: no such file"
    elif [ -n "$anchor" ] && ! grep -q "id=\"$anchor\"" "$target_file"; then
      fail "$pname links to $link: no id \"$anchor\" there"
    fi
  done < "$tmp/links.txt"
done
for css in "$site"/assets/*.css "$site"/assets/*.js; do
  [ -f "$css" ] || continue
  if grep -Eq 'url\((https?:)?//|@import|https?://' "$css"; then
    fail "$(basename "$css") refers to another site"
  fi
done

# --- the menu ---------------------------------------------------------------------------
# The menu at the side is the same on every page but for the mark on the open page and the list
# of its sections: every page is in it, the open one is marked, and each of its sections (each
# <h2 id="...">, where it has more than one) is in the list. An id is on a page once.
menu_of=""
for page in "$site"/*.html; do
  pname=$(basename "$page")
  sed -n '/<nav class="menu"/,/<\/nav>/p' "$page" > "$tmp/menu.txt"
  grep -q "<a href=\"$pname\" aria-current=\"page\">" "$tmp/menu.txt" || fail "$pname is not marked as the open page in its menu"
  sed -e '/<ul class="sections">/d' -e 's/ aria-current="page"//' -e 's/<\/li>$//' "$tmp/menu.txt" > "$tmp/menu-plain.txt"
  if [ -z "$menu_of" ]; then
    menu_of=$pname
    cp "$tmp/menu-plain.txt" "$tmp/menu-first.txt"
  elif ! cmp -s "$tmp/menu-first.txt" "$tmp/menu-plain.txt"; then
    fail "the menu of $pname is not the menu of $menu_of"
    diff "$tmp/menu-first.txt" "$tmp/menu-plain.txt" | head -n 5
  fi
  grep -q "<a href=\"$pname\"" "$tmp/menu-first.txt" || fail "the menu has no link to $pname"
  sed 's/^<h2 id="\([^"]*\)".*/\1/;t;d' "$page" > "$tmp/sections.txt"
  if [ "$(wc -l < "$tmp/sections.txt")" -gt 1 ]; then
    while read -r id; do
      grep -q "<a href=\"#$id\">" "$tmp/menu.txt" || fail "the menu of $pname has no link to its section #$id"
    done < "$tmp/sections.txt"
  fi
  for id in $(grep -oE '<[a-zA-Z][^>]*>' "$page" | grep -oE ' id="[^"]*"' | sort | uniq -d | sed -e 's/^ id="//' -e 's/"$//'); do
    fail "$pname has the id \"$id\" twice"
  done
done
echo "ok    one menu on every page, with the sections of the open one"

# --- site/reference.html: every function, and nothing else ------------------------------
reference=0
if [ -n "$src" ]; then
  # The names the checker takes as built-in functions: those it compares the called name with,
  # and those of its tables (the math of one number, the integer conversions, the algebra).
  {
    grep -o 'fn == "[A-Za-z_0-9]*"' "$src/typecheck.cpp" | sed -e 's/^fn == "//' -e 's/"$//'
    sed -n '/unary_math = {/,/};/p' "$src/typecheck.cpp" | grep -o '"[a-z0-9_]*"' | tr -d '"'
    grep -o '{"[a-z0-9]*", K::' "$src/typecheck.cpp" | sed -e 's/^{"//' -e 's/", K::$//'
    grep -o '{"ga_[a-z_0-9]*"' "$src/typecheck.cpp" | sed -e 's/^{"//' -e 's/"$//'
  } | sed 's/^/fn-/' > "$tmp/want.txt"
  sed -n '/static bool is_par_op/,/return ops.count/p' "$src/typecheck.cpp" | grep -o '"[a-z_]*"' | tr -d '"' |
    sed 's/^/par-/' >> "$tmp/want.txt"
  sed -n '/builtin_gates() noexcept {/,/};/p' "$src/quantum.cpp" | grep -o '{"[a-z]*", [0-9]' |
    sed -e 's/^{"//' -e 's/", [0-9]$//' -e 's/^/gate-/' >> "$tmp/want.txt"
  for module in $("$bin" lib | sed -n 's/^std:\([a-z]*\) - .*/\1/p'); do
    "$bin" lib "std:$module" | sed -n 's/^def \([A-Za-z_][A-Za-z_0-9.]*\).*/\1/p' | tr . - |
      sed "s/^/std-$module-/" >> "$tmp/want.txt"
  done
  sort -u "$tmp/want.txt" -o "$tmp/want.txt"
  grep -o '<dt id="[^"]*"' "$site/reference.html" | sed -e 's/^<dt id="//' -e 's/"$//' | sort > "$tmp/have.txt"
  reference=$(wc -l < "$tmp/want.txt")
  [ "$reference" -gt 400 ] || fail "only $reference functions found in src/ and the library: the check reads them wrong"
  for id in $(comm -23 "$tmp/want.txt" "$tmp/have.txt"); do fail "reference.html has no entry $id"; done
  for id in $(comm -13 "$tmp/want.txt" "$tmp/have.txt"); do fail "reference.html has an entry $id for no function"; done
  for id in $(uniq -d "$tmp/have.txt"); do fail "reference.html has two entries $id"; done
  echo "ok    reference.html explains each of $reference functions and gates"
fi

echo
echo "$programs programs, $blocks blocks on $(ls "$site"/*.html | wc -l) pages, $links internal links${src:+, $reference functions on reference.html}"
if [ -s "$tmp/fragments.txt" ]; then
  echo "pieces of Conforma shown without being run or checked (data-fragment):"
  sed 's/^/  /' "$tmp/fragments.txt"
fi
if [ "$failures" -ne 0 ]; then
  echo "$failures failure(s)"
  exit 1
fi
echo "every check passed"
