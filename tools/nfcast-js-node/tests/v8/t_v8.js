// the key names and value types of getHeapStatistics match Node; the values are the spike's own
const v8 = require('v8');
const s = v8.getHeapStatistics();
const keys = Object.keys(s).sort();
console.log('keys', keys.length, keys.join(','));
console.log('types', [...new Set(keys.map((k) => typeof s[k]))].join(','));
console.log('limitPositive', s.heap_size_limit > 0);
