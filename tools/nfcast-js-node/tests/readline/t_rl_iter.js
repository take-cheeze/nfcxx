// stdin comes from input2.txt; lines are read with for await, and the promise form of question answers first
const readline = require('readline/promises');
(async () => {
  const rl = readline.createInterface({ input: process.stdin, output: process.stdout });
  const answer = await rl.question('who? ');
  console.log('answer ' + answer);
  for await (const line of rl) console.log('got ' + line);
  console.log('done');
})();
