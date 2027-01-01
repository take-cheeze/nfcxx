const path = require('path');
const show = (s) => { try { const r = require.resolve(s); console.log(s, '->', path.relative(__dirname, r)); } catch (e) { console.log(s, 'threw', e.code); } };
show('./sub/a.js');
show('./sub/a');
show('./sub');
show('dep');
show('fs');
show('node:path');
show('./missing');
