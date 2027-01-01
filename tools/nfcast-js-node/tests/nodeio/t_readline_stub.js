// spike-only: readline's interface stub (Node needs a real input stream, so this is not compared with Node)
const readline = require('readline');
const rl = readline.createInterface({ input: null, output: null });
console.log('rlType', [typeof rl.question, typeof rl.close, typeof rl.on]);
rl.on('close', () => console.log('rlClose fired'));
rl.close(); rl.close();
console.log('rlClosedTwice ok');
