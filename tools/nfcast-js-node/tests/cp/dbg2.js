const cp=require('child_process');
const c=cp.spawn('sh',['-c','echo hi; exit 7']);
console.log('id', c._id);
setTimeout(()=>console.log('tick'),300);
