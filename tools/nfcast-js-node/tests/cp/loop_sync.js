const cp = require('child_process');
for (let i = 0; i < 400; i++) { try { cp.execSync('exit 4', { stdio: 'pipe' }); } catch (e) {} }
console.log('done');
