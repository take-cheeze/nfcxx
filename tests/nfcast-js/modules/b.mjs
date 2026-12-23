import { hoisted } from './main.mjs';
export let x = 1;
export function inc() { x++; }
export var y = 'y';
export default 'the default';
console.log('b runs', typeof hoisted);
