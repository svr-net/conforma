// Calls the functions exported.conforma exports, from JavaScript: tests/native.sh builds
// the program with `conforma build --target wasm --lib` (exported.js and exported.wasm in
// a directory of its own) and runs `node exported.js <that exported.js>`. It prints what
// exported.c prints, the lines of exported.expected.
const conformaLoad = require(process.argv[2]);

function report(call) {
  try {
    const value = call();
    console.log('ok');
    return value;
  } catch (error) {
    process.stdout.write(error.message);
    return undefined;
  }
}

conformaLoad().then((lib) => {
  console.log('add: ' + lib.add(40n, 2n));
  console.log('greet: ' + lib.greet('world'));
  console.log('mean: ' + lib.mean(new Float64Array([1, 2, 3, 4])));
  console.log('scaled: ' + Array.from(lib.scaled([0.5, 1.5, 2.25], 2)).join(' '));
  console.log('sum: ' + lib.sum(new Uint8Array([1, 2, 3, 250])));
  console.log('utf8: ' + Array.from(lib.utf8('hé')).join(' '));
  console.log('is_even: ' + lib.is_even(-4) + ' ' + lib.is_even(7));
  console.log('next: ' + lib.next(9223372036854775807n));
  const first = lib.deposit(5);
  console.log('deposit: ' + first + ' ' + lib.deposit(7));
  lib.note('from the host');
  try {
    console.log('third: ' + lib.third([1, 2]));
  } catch (error) {
    console.log('third: 0');
    process.stdout.write(error.message);
  }
  const again = report(() => lib.add(1, 2));
  console.log('add again: ' + again);
  report(() => lib.close());
  console.log('after close: ' + lib.deposit(1));
  lib.close();
});
