// Calls the functions webgpu.conforma exports, from JavaScript: in Node.js, where
// tests/native.sh runs `node webgpu.js <the library's loader>` and the GPU is simulated on the
// CPU, it prints what webgpu.c prints (webgpu.expected); in a browser with WebGPU, where the page
// tests/browser.sh makes calls `calls`, each function gives a Promise and the page shows the
// lines of webgpu.browser.expected. `await` takes a result and a Promise alike.
// `load` loads the library again with other options: here the host's choice of the CPU's
// compiled loops, whose digits the other levels are held to.
async function calls(lib, put, load) {
  for (const on of [lib, await load({ math: 'cpu' })]) {
    put('level: ' + (await on.level()) + '\n');
    for (const n of [1, 9, 4097, 9001]) put((await on.kernels(n)) + '\n');
  }
}

if (typeof window === 'undefined') {
  const conformaLoad = require(process.argv[2]);
  conformaLoad().then((lib) => calls(lib, (text) => process.stdout.write(text), conformaLoad));
}
