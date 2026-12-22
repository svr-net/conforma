#!/bin/sh
# WebAssembly libraries (`conforma build --target wasm --lib`) in a browser: each program of
# tests/native/exported/ is built as a library, a page loads it with the program's
# JavaScript host (<name>.js, the one tests/native.sh runs in Node.js), and Chromium's
# headless shell shows the page, with WebGPU (on the shell's SwiftShader, a GPU on the CPU).
# What the page shows - what the host and the program printed - must be what
# <name>.browser.expected holds, if there is one (a library whose math runs on WebGPU in the
# browser names another level than natively and in Node.js), else <name>.expected.
#
#   tests/browser.sh build <absolute path of conforma> <tests/native/exported/> <site>
#       (where em++ is) builds each library into <site>/<name>/ with its page
#   tests/browser.sh run <site>
#       (where chromium-headless-shell is) serves <site> and shows each page
set -u

if [ "${1:-}" = build ]; then
  bin=$2
  exported=$3
  site=$4
  failures=0
  # The server's one script: an answer a fifth of a second late. A page asks for it, again and
  # again, until it is done: the shell's clock (--virtual-time-budget) does not run while a
  # request is waiting, and so it waits for what the GPU does, which it does not count.
  mkdir -p "$site/cgi-bin"
  printf '#!/bin/sh\nsleep 0.2\nprintf "Content-Type: text/plain\\r\\n\\r\\nheld\\n"\n' > "$site/cgi-bin/hold"
  chmod +x "$site/cgi-bin/hold"
  for f in "$exported"/*.conforma; do
    name=$(basename "$f" .conforma)
    mkdir -p "$site/$name/lib"
    if ! (cd "$exported" && "$bin" build --target wasm --lib "$name.conforma" -o "$site/$name/lib/$name" > "$site/$name/build.txt" 2>&1) ||
      grep -q "warning:" "$site/$name/build.txt"; then
      echo "FAIL  build $name"
      head -n 30 "$site/$name/build.txt"
      failures=$((failures + 1))
      continue
    fi
    cp "$exported/$name.js" "$exported/$name.expected" "$site/$name/"
    if [ -f "$exported/$name.browser.expected" ]; then cp "$exported/$name.browser.expected" "$site/$name/$name.expected"; fi
    # The page: the library's loader, then the host, whose calls write on the page what the
    # program prints and what the host does. The title says when they are done.
    cat > "$site/$name/index.html" << END
<!DOCTYPE html>
<html>
<head><meta charset="utf-8"></head>
<body>
<pre id="out"></pre>
<script src="lib/$name.js"></script>
<script src="$name.js"></script>
<script>
var out = document.getElementById('out');
function put(text) { out.textContent += text; }
function say(text) { put(text + '\\n'); }
var holding = true;
function hold() { if (holding) fetch('/cgi-bin/hold', { cache: 'no-store' }).then(hold, hold); }
hold();
conformaLoad({ print: say, printErr: say })
  .then(function (lib) {
    return calls(lib, put, function (more) { return conformaLoad(Object.assign({ print: say, printErr: say }, more)); });
  })
  .catch(function (error) { say('the page failed: ' + error); })
  .then(function () { holding = false; document.title = 'done'; });
</script>
</body>
</html>
END
    echo "built $name"
  done
  exit "$failures"
fi

site=$2
tmp=$(mktemp -d)
failures=0
chromium-headless-shell --version
# The module is served as application/wasm, so that the browser compiles it as it arrives.
printf '.wasm:application/wasm\n.js:text/javascript\n' > "$tmp/httpd.conf"
busybox httpd -f -p 127.0.0.1:8123 -h "$site" -c "$tmp/httpd.conf" &
server=$!
sleep 1
for page in "$site"/*/index.html; do
  name=$(basename "$(dirname "$page")")
  # --virtual-time-budget: the page's work (the module fetched and compiled, the calls)
  # is done before the page is dumped; the page holds the clock while the GPU works.
  # --enable-unsafe-webgpu: WebGPU, which the shell keeps behind the flag. A page may take
  # minutes: on SwiftShader each kernel of the QPU simulated on WebGPU waits for the GPU
  # (webgpu_qpu took 73 s on 4 cores here).
  started=$(date +%s)
  timeout 600 chromium-headless-shell --no-sandbox --enable-unsafe-webgpu --disable-dev-shm-usage --user-data-dir="$tmp/profile" \
    --virtual-time-budget=60000 --dump-dom "http://127.0.0.1:8123/$name/index.html" > "$tmp/$name.dom" 2> "$tmp/$name.log"
  # What the page shows: the text of <pre id="out">, as it was written.
  awk '
    !inside { at = index($0, "<pre id=\"out\">"); if (!at) next; inside = 1; $0 = substr($0, at + 14) }
    { end = index($0, "</pre>"); if (end) { printf "%s", substr($0, 1, end - 1); exit } print }
  ' "$tmp/$name.dom" | sed -e 's/&lt;/</g' -e 's/&gt;/>/g' -e 's/&quot;/"/g' -e "s/&#39;/'/g" -e 's/&amp;/\&/g' > "$tmp/$name.txt"
  echo "measured: $name took $(( $(date +%s) - started )) s"
  if ! grep -q "<title>done</title>" "$tmp/$name.dom"; then
    echo "FAIL  browser $name: the page did not finish"
    head -n 20 "$tmp/$name.txt" "$tmp/$name.log"
    failures=$((failures + 1))
  elif cmp -s "$tmp/$name.txt" "$site/$name/$name.expected"; then
    echo "ok    browser tests/native/exported/$name.conforma"
  else
    echo "FAIL  browser $name: not the expected output"
    diff "$tmp/$name.txt" "$site/$name/$name.expected" | head -n 20
    failures=$((failures + 1))
  fi
done
kill "$server"
rm -rf "$tmp"
if [ "$failures" -ne 0 ]; then
  echo "$failures browser check(s) failed"
  exit 1
fi
echo "all browser checks passed"
