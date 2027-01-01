// stdin comes from input.txt (the last line has no newline)
const readline = require('readline');
const rl = readline.createInterface({ input: process.stdin, output: process.stdout, terminal: false });
rl.question('name? ', (a) => {
  console.log('hello ' + a);
  let n = 0;
  rl.on('line', (l) => { n++; console.log('line ' + n + ': ' + l); });
  rl.on('close', () => console.log('closed after ' + n + ' lines'));
});
