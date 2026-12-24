const log = [], res = n => ({ async [Symbol.asyncDispose]() { log.push('end ' + n); } });
for (await using x of [res(1), res(2)]) log.push('body');
console.log(log.join());
