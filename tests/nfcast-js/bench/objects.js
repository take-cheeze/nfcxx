// Small objects, prototype chains, closures and strings, allocating all the time: the style of a game engine's scripts
// (RPG Maker MV's constructor functions and `initialize` chains) and of a parser built from closures.
function Sprite() { this.initialize.apply(this, arguments); }
Sprite.prototype.initialize = function(x, y) {
  this.x = x; this.y = y; this.visible = true; this.children = []; this.opacity = 255;
};
Sprite.prototype.update = function() {
  var c = this.children;
  for (var i = 0; i < c.length; i++) c[i].update();
};
Sprite.prototype.addChild = function(s) { this.children.push(s); s.parent = this; return s; };
Sprite.prototype.weight = function() { return this.x + this.y; };

function Sprite_Character() { this.initialize.apply(this, arguments); }
Sprite_Character.prototype = Object.create(Sprite.prototype);
Sprite_Character.prototype.constructor = Sprite_Character;
Sprite_Character.prototype.initialize = function(x, y, speed) {
  Sprite.prototype.initialize.call(this, x, y);
  this.speed = speed; this.pattern = 0; this.frame = { x: 0, y: 0, w: 48, h: 48 };
};
Sprite_Character.prototype.update = function() {
  Sprite.prototype.update.call(this);
  this.x += this.speed; if (this.x > 816) this.x -= 816;
  this.pattern = (this.pattern + 1) % 4;
  this.frame = { x: this.pattern * 48, y: this.frame.y, w: 48, h: 48 };
  this.opacity = this.visible ? Math.min(255, this.opacity + 8) : Math.max(0, this.opacity - 8);
};
Sprite_Character.prototype.weight = function() { return Sprite.prototype.weight.call(this) + this.frame.x + this.opacity; };

class Battler {
  constructor(name, hp, atk, def) { this.name = name; this.hp = hp; this.mhp = hp; this.atk = atk; this.def = def; this.states = new Map(); }
  get alive() { return this.hp > 0; }
  addState(id, turns) { this.states.set(id, (this.states.get(id) || 0) + turns); }
  tick() {
    for (const [id, turns] of this.states) { if (turns <= 1) this.states.delete(id); else this.states.set(id, turns - 1); }
  }
}

// A parser from closures: each combinator returns a function from a position to a result object or null.
const lit = s => (src, i) => src.startsWith(s, i) ? { v: s, i: i + s.length } : null;
const cls = f => (src, i) => i < src.length && f(src.charCodeAt(i)) ? { v: src[i], i: i + 1 } : null;
const seq = (...ps) => (src, i) => { const out = []; for (const p of ps) { const r = p(src, i); if (!r) return null; out.push(r.v); i = r.i; } return { v: out, i }; };
const alt = (...ps) => (src, i) => { for (const p of ps) { const r = p(src, i); if (r) return r; } return null; };
const many = p => (src, i) => { const out = []; for (;;) { const r = p(src, i); if (!r) return { v: out, i }; out.push(r.v); i = r.i; } };
const map = (p, f) => (src, i) => { const r = p(src, i); return r ? { v: f(r.v), i: r.i } : null; };
const digit = cls(c => c >= 48 && c <= 57), ws = many(lit(" "));
const tok = p => map(seq(p, ws), a => a[0]);
const num = tok(map(seq(digit, many(digit)), a => Number(a[0] + a[1].join(""))));
let expr;
const atom = alt(num, map(seq(tok(lit("(")), (s, i) => expr(s, i), tok(lit(")"))), a => a[1]));
const term = map(seq(atom, many(seq(tok(alt(lit("*"), lit("%"))), atom))), a => a[1].reduce((x, o) => o[0] === "*" ? (x * o[1]) % 1000003 : x % (o[1] || 1), a[0]));
expr = map(seq(term, many(seq(tok(alt(lit("+"), lit("-"))), term))), a => a[1].reduce((x, o) => o[0] === "+" ? x + o[1] : x - o[1], a[0]));

const N = typeof BENCH_N === "number" ? BENCH_N : 1;
// 1. a scene of sprites updated every frame
const scene = new Sprite(0, 0);
for (let i = 0; i < 40; i++) {
  const row = scene.addChild(new Sprite(0, i * 12));
  for (let j = 0; j < 10; j++) row.addChild(new Sprite_Character(j * 48, i * 12, 1 + (i + j) % 5)).visible = (i * j) % 3 !== 0;
}
let w = 0;
for (let frame = 0; frame < 300 * N; frame++) {
  scene.update();
  if (frame % 60 === 0) for (const row of scene.children) w += row.children.reduce((a, s) => a + s.weight(), 0);
}
console.log("sprites", w);
// 2. a battle: objects, a Map per battler, damage formulas as closures, strings for the log
const formulas = [(a, b) => a.atk * 4 - b.def * 2, (a, b) => Math.floor(a.atk * 1.5) + 10, (a, b) => Math.max(1, a.atk - b.def)];
let logLen = 0, turns = 0;
for (let fight = 0; fight < 250 * N; fight++) {
  const party = ["Harold", "Therese", "Marsha", "Lucius"].map((n, i) => new Battler(n, 450 + i * 30 + fight % 7, 30 + i * 3, 18 + i));
  const troop = [0, 1, 2].map(i => new Battler("Slime " + String.fromCharCode(65 + i), 300 + i * 40, 25 + fight % 5, 12 + i));
  const log = [];
  for (let t = 0; t < 60 && party.some(b => b.alive) && troop.some(b => b.alive); t++, turns++) {
    for (const [side, foes] of [[party, troop], [troop, party]]) {
      for (const a of side.filter(b => b.alive)) {
        const targets = foes.filter(b => b.alive);
        if (!targets.length) break;
        const b = targets[(t + a.atk) % targets.length], dmg = Math.max(0, formulas[(t + a.def) % 3](a, b));
        b.hp -= dmg;
        if (t % 4 === 0) b.addState(1 + t % 3, 2);
        log.push(`${a.name} hits ${b.name} for ${dmg}${b.alive ? "" : " (down)"}`);
      }
    }
    for (const b of party) b.tick();
    for (const b of troop) b.tick();
  }
  logLen += log.join("\n").length;
}
console.log("battle", turns, logLen);
// 3. the parser
let acc = 0;
for (let k = 0; k < 1500 * N; k++) {
  const src = `(${k} + 17) * ${k % 13 + 2} - (4 * (${k % 7} + 3) + ${k}) % 97 * 2`;
  const r = expr(src, 0);
  if (!r || r.i !== src.length) throw new Error("parse failed: " + src);
  acc = (acc + r.v) % 1000000007;
}
console.log("parser", acc);
