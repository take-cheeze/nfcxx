// The idioms of RPG Maker MV's rpg_*.js: constructor functions with `initialize`, prototype chains made with Object.create,
// static manager objects, accessors made with Object.defineProperty(ies), `apply(this, arguments)`, bound callbacks.
function Point() { this.initialize.apply(this, arguments); }
Point.prototype.initialize = function (x, y) { this.x = x || 0; this.y = y || 0; };
function Rectangle() { this.initialize.apply(this, arguments); }
Rectangle.prototype = Object.create(Point.prototype);
Rectangle.prototype.constructor = Rectangle;
Rectangle.prototype.initialize = function (x, y, width, height) { Point.prototype.initialize.call(this, x, y); this.width = width; this.height = height; };
Object.defineProperty(Rectangle.prototype, 'right', { get: function () { return this.x + this.width; }, configurable: true });
Object.defineProperties(Rectangle.prototype, {
  bottom: { get: function () { return this.y + this.height; }, configurable: true },
  area: { get: function () { return this.width * this.height; }, set: function (v) { this.width = v / this.height; }, configurable: true }
});
var r = new Rectangle(1, 2, 30, 40);
r.area = 400;
console.log(r.right, r.bottom, r.area, r.width, r instanceof Point, r.constructor === Rectangle, JSON.stringify(r));

Number.prototype.clamp = function (min, max) { return Math.min(Math.max(this, min), max); };
Number.prototype.mod = function (n) { return ((this % n) + n) % n; };
Number.prototype.padZero = function (length) { return String(this).padZero(length); };
String.prototype.padZero = function (length) { var s = this; while (s.length < length) { s = '0' + s; } return s; };
String.prototype.format = function () { var args = arguments, s = this, i; for (i = 0; i < args.length; i++) s = s.split('%' + (i + 1)).join(args[i]); return s; };
String.prototype.contains = function (string) { return this.indexOf(string) >= 0; };
Array.prototype.clone = function () { return this.slice(0); };
Array.prototype.contains = function (element) { return this.indexOf(element) >= 0; };
Object.defineProperty(Array.prototype, 'equals', { enumerable: false, value: function (array) {
  if (!array || this.length !== array.length) return false;
  for (var i = 0; i < this.length; i++) { if (this[i] instanceof Array && array[i] instanceof Array) { if (!this[i].equals(array[i])) return false; } else if (this[i] !== array[i]) return false; }
  return true;
} });
Math.randomInt = function (max) { return Math.floor(max * Math.random()); };
console.log((15).clamp(0, 10), (-3).mod(5), (7).padZero(3), '%1 attacks %2!'.format('Hero', 'Slime'), 'abc'.contains('b'), [1, [2, 3]].equals([1, [2, 3]]), [1, 2].clone().contains(2), Math.randomInt(1));
var keys = []; for (var key in [1, 2]) keys.push(key); for (key in 'ab') keys.push(key); console.log(keys.join());

function DataManager() { throw new Error('This is a static class'); }
DataManager._globalId = 'RPGMV';
DataManager._databaseFiles = [{ name: '$dataActors', src: 'Actors.json' }, { name: '$dataItems', src: 'Items.json' }];
DataManager.loadDatabase = function () { for (var i = 0; i < this._databaseFiles.length; i++) { var name = this._databaseFiles[i].name; this.loadDataFile(name, this._databaseFiles[i].src); } };
DataManager.loadDataFile = function (name, src) { globalThis[name] = JSON.parse('[null,{"id":1,"name":"' + src + '","note":"<tag:5>","meta":{}}]'); DataManager.onLoad(globalThis[name]); };
DataManager.onLoad = function (object) { var array = object; if (Array.isArray(array)) { for (var i = 0; i < array.length; i++) { var data = array[i]; if (data && data.note !== undefined) { this.extractMetadata(data); } } } };
DataManager.extractMetadata = function (data) { var open = data.note.indexOf('<'), colon = data.note.indexOf(':'), close = data.note.indexOf('>'); data.meta[data.note.substring(open + 1, colon)] = data.note.substring(colon + 1, close); };
DataManager.loadDatabase();
console.log($dataActors[1].name, $dataItems[1].meta.tag, $dataActors[0], typeof DataManager, (function () { try { new DataManager(); } catch (e) { return e.message; } })());

function Game_BattlerBase() { this.initialize.apply(this, arguments); }
Game_BattlerBase.TRAIT_PARAM = 21;
Object.defineProperties(Game_BattlerBase.prototype, { hp: { get: function () { return this._hp; }, configurable: true }, mhp: { get: function () { return this.param(0); }, configurable: true } });
Game_BattlerBase.prototype.initialize = function () { this.initMembers(); };
Game_BattlerBase.prototype.initMembers = function () { this._hp = 1; this._states = []; this._paramPlus = [0, 0, 0, 0, 0, 0, 0, 0]; };
Game_BattlerBase.prototype.param = function (paramId) { var value = this.paramBase(paramId) + this._paramPlus[paramId]; return Math.round(value.clamp(1, 999999)); };
Game_BattlerBase.prototype.paramBase = function () { return 0; };
Game_BattlerBase.prototype.setHp = function (hp) { this._hp = hp; this.refresh(); };
Game_BattlerBase.prototype.refresh = function () { this._hp = this._hp.clamp(0, this.mhp); };
Game_BattlerBase.prototype.isDead = function () { return this.hp === 0; };
function Game_Actor() { this.initialize.apply(this, arguments); }
Game_Actor.prototype = Object.create(Game_BattlerBase.prototype);
Game_Actor.prototype.constructor = Game_Actor;
Game_Actor.prototype.initialize = function (actorId) { Game_BattlerBase.prototype.initialize.call(this); this._actorId = actorId; this._level = 5; this.setHp(9999); };
Game_Actor.prototype.paramBase = function (paramId) { return [450, 90][paramId] + this._level * 10; };
var actor = new Game_Actor(1);
actor.setHp(actor.hp - 120);
console.log(actor.hp, actor.mhp, actor.isDead(), actor instanceof Game_BattlerBase, Object.keys(actor).join(), Game_BattlerBase.TRAIT_PARAM);
var _alias = Game_Actor.prototype.paramBase;
Game_Actor.prototype.paramBase = function (paramId) { return _alias.call(this, paramId) + 1000; };
console.log(actor.mhp, actor.hp);

function Game_Interpreter() { this._list = [{ code: 122, parameters: [1, 1, 0, 0, 42] }, { code: 355, parameters: ['$gameVariables[2] = $gameVariables[1] * 2'] }, { code: 0, parameters: [] }]; this._index = 0; }
var $gameVariables = [0, 0, 0];
Game_Interpreter.prototype.update = function () { while (this.executeCommand()) { } };
Game_Interpreter.prototype.executeCommand = function () { var command = this._list[this._index]; if (!command || command.code === 0) return false; this._params = command.parameters; var methodName = 'command' + command.code; if (typeof this[methodName] === 'function') { if (!this[methodName]()) return false; } this._index++; return true; };
Game_Interpreter.prototype.command122 = function () { for (var i = this._params[0]; i <= this._params[1]; i++) $gameVariables[i] = this._params[4]; return true; };
Game_Interpreter.prototype.command355 = function () { eval(this._params[0]); return true; };
new Game_Interpreter().update();
console.log($gameVariables.join());

var listeners = [];
function Window_Command() { this._handlers = {}; this._name = 'cmd'; }
Window_Command.prototype.setHandler = function (symbol, method) { this._handlers[symbol] = method; };
Window_Command.prototype.callHandler = function (symbol) { if (this._handlers[symbol]) this._handlers[symbol](); };
function Scene_Menu() { this._log = []; this._w = new Window_Command(); this._w.setHandler('ok', this.onOk.bind(this)); this._w.setHandler('cancel', this.popScene.bind(this, 'popped')); }
Scene_Menu.prototype.onOk = function () { this._log.push('ok'); };
Scene_Menu.prototype.popScene = function (how) { this._log.push(how); };
var scene = new Scene_Menu(); scene._w.callHandler('ok'); scene._w.callHandler('cancel'); scene._w.callHandler('missing');
console.log(scene._log.join());
var JsonEx = {};
JsonEx._encode = function (value, depth) { var type = Object.prototype.toString.call(value); if (type === '[object Object]' || type === '[object Array]') { var constructorName = value.constructor.name; if (constructorName !== 'Object' && constructorName !== 'Array') value['@'] = constructorName; for (var k in value) { if (value.hasOwnProperty(k)) value[k] = JsonEx._encode(value[k], depth + 1); } } return value; };
JsonEx._decode = function (value) { var type = Object.prototype.toString.call(value); if (type === '[object Object]' || type === '[object Array]') { if (value['@']) { var constructor = globalThis[value['@']]; if (constructor) { value = Object.setPrototypeOf(value, constructor.prototype); } } for (var k in value) { if (value.hasOwnProperty(k)) value[k] = JsonEx._decode(value[k]); } } return value; };
var saved = JSON.stringify(JsonEx._encode({ party: [new Game_Actor(1)], gold: 100 }, 0));
var loaded = JsonEx._decode(JSON.parse(saved));
console.log(saved.length > 50, loaded.party[0] instanceof Game_Actor, loaded.party[0].mhp, loaded.gold, loaded.party[0]['@']);
