// Date in a zone with summer time (run.sh sets TZ), and the date strings that browsers read. Apart from the zone's name in
// brackets the output is Node.js's with TZ=America/New_York.
var P = console.log;
for (var s of ['2026/12/24','2026/12/24 10:05','12/24/2026','12/24/2026, 4:56:34 PM','Dec 24, 2026','December 24, 2026 10:00 PM','24 December 2026','2026-12-24 10:00:00','2026-12-24T10:00','2026-12-24','Thu Dec 24 2026','2026-3-8','1/2/70','Mar 10 2024 02:30','2024-3-10 2:30','2026-12-24T10:00:00+0900','2026-12-24 10:00Z','foo','2026','2026-13-01','1995-02-31','Sat, 01 Jan 2000 00:00:00 EST','24:00 Jan 1 2000','12 am Jan 1 2000','Jan 1 2000 12:30 am'])
  { var d=new Date(s); P(s,'|',+d, isNaN(d)?'':d.toISOString()); }
var d=new Date(1766552194075); P(d.toString(),'|',d.toLocaleString(),'|',d.toLocaleDateString(),'|',d.toLocaleTimeString(),'|',d.getTimezoneOffset(),d.getHours(),d.getDay());
var e=new Date(2024,2,10,2,30); P(+e,e.toString()); e=new Date(2024,10,3,1,30); P(+e,e.toString()); e.setHours(0); P(+e); e.setFullYear(1950); P(+e, e.toTimeString());
P(new Date(NaN).toLocaleString());
