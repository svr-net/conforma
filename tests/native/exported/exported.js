// Calls the functions exported.conforma exports, from JavaScript, and prints what
// exported.c prints, the lines of exported.expected: in Node.js, where tests/native.sh
// runs `node exported.js <the library's loader>`, and in a browser, where the page
// tests/browser.sh makes loads the library's loader and then this file, and calls `calls`
// with a function that writes on the page.
function calls(lib, put) {
  const line = (text) => put(text + '\n');
  // A call that throws nothing went well; one that throws shows its message.
  const report = (call) => {
    try {
      const value = call();
      line('ok');
      return value;
    } catch (error) {
      put(error.message);
      return undefined;
    }
  };
  line('add: ' + lib.add(40n, 2n));
  line('greet: ' + lib.greet('world'));
  line('mean: ' + lib.mean(new Float64Array([1, 2, 3, 4])));
  line('scaled: ' + Array.from(lib.scaled([0.5, 1.5, 2.25], 2)).join(' '));
  line('sum: ' + lib.sum(new Uint8Array([1, 2, 3, 250])));
  line('utf8: ' + Array.from(lib.utf8('hé')).join(' '));
  line('is_even: ' + lib.is_even(-4) + ' ' + lib.is_even(7));
  line('next: ' + lib.next(9223372036854775807n));
  const first = lib.deposit(5);
  line('deposit: ' + first + ' ' + lib.deposit(7));
  lib.note('from the host');
  try {
    line('third: ' + lib.third([1, 2]));
  } catch (error) {
    line('third: 0');
    put(error.message);
  }
  const again = report(() => lib.add(1, 2));
  line('add again: ' + again);
  report(() => lib.close());
  line('after close: ' + lib.deposit(1));
  lib.close();
}

if (typeof window === 'undefined') {
  const conformaLoad = require(process.argv[2]);
  conformaLoad().then((lib) => calls(lib, (text) => process.stdout.write(text)));
}
