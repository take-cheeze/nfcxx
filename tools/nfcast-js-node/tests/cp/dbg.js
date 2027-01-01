const cp=require('child_process');
const c=cp.spawn('sh',['-c','echo hi; exit 7']);
c.on('exit',(a,b)=>console.log('exit',a,b));
c.on('close',(a)=>console.log('close',a));
console.log('pid', typeof c.pid, c.pid>0);
