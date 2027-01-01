var assert = require("assert");
require(process.argv[2]);
var node = globalThis.__qc.el("Item", null);

node.set("status", "ready");
node.defaults({ status: "idle", extra: "keep", regs: { enable: false, deep: { x: 1 } } });
assert.strictEqual(node.props.status, "ready");
assert.strictEqual(node.props.extra, "keep");
assert.strictEqual(node.props.regs.enable, false);
assert.strictEqual(node.props.regs.deep.x, 1);

node.defaults({ regs: { enable: true, deep: { y: 2 } } });
assert.strictEqual(node.props.regs.enable, false);
assert.strictEqual(node.props.regs.deep.x, 1);
assert.strictEqual(node.props.regs.deep.y, 2);

assert.throws(function() { node.defaults(5); });

node.set("params", [{ key: "a", value: 1 }, { key: "b", value: 2 }]);
var rows = node.rows("params", "key");
assert.strictEqual(rows.length, 2);
assert.strictEqual(rows[1].key, "b");
assert.strictEqual(rows[1].value, 2);

node.set("nums", [1, 2]);
var nums = node.rows("nums");
assert.deepStrictEqual(nums.map(function(r) { return r.value; }), [1, 2]);

node.set("params", [{ key: "c", value: 3 }]);
assert.strictEqual(node.rows("params", "key").length, 1);
assert.strictEqual(node.rows("params", "key")[0].key, "c");

node.set("wheels", { left: { speed: 1 }, right: { speed: 2 } });
var wheels = node.rows("wheels");
assert.strictEqual(wheels.length, 2);
assert.strictEqual(wheels[0].key, "left");
assert.strictEqual(wheels[1].speed, 2);
assert.strictEqual(node.props.wheels.left.key, undefined);

node.set("counts", { a: 1, b: 2 });
var counts = node.rows("counts");
assert.strictEqual(counts.length, 2);
assert.strictEqual(counts[0].key, "a");
assert.strictEqual(counts[0].value, 1);

node.set("wheels", {});
assert.strictEqual(node.rows("wheels").length, 0);

console.log("runtime defaults OK");
