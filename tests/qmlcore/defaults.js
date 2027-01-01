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
assert.strictEqual(rows.count, 2);
assert.strictEqual(rows.rows[1].key, "b");
assert.strictEqual(rows.rows[1].value, 2);
assert.strictEqual(node.rows("params", "key"), rows);

var rebuilds = 0;
rows.subs.push(function() { rebuilds += 1; });
var rolls = [];
rows.repeater = { delegates: [{ set: function(k, v) { rolls.push([0, k, v]); } },
                              { set: function(k, v) { rolls.push([1, k, v]); } }] };

node.set("params", [{ key: "a", value: 1 }, { key: "b", value: 20 }]);
assert.strictEqual(rebuilds, 0);
assert.strictEqual(rows.rows[1].value, 20);
assert.ok(rolls.some(function(r) { return r[0] === 1 && r[1] === "value" && r[2] === 20; }),
    "the changed row reaches its delegate");
assert.ok(!rolls.some(function(r) { return r[0] === 0; }), "an unchanged row keeps its delegate");

node.set("params", [{ key: "a", value: 1 }, { key: "b", value: 20 }, { key: "c", value: 3 }]);
assert.strictEqual(rebuilds, 1, "a new row rebuilds the repeater");
assert.strictEqual(rows.count, 3);

node.set("params", [{ key: "c", value: 3 }]);
assert.strictEqual(rebuilds, 2);
assert.strictEqual(rows.count, 1);
assert.strictEqual(rows.rows[0].key, "c");

node.set("nums", [1, 2]);
var nums = node.rows("nums");
assert.deepStrictEqual(nums.rows.map(function(r) { return r.value; }), [1, 2]);
node.set("nums", [1, 2, 3]);
assert.strictEqual(rebuilds, 2, "another field leaves the first model alone");

node.set("wheels", { left: { speed: 1 }, right: { speed: 2 } });
var wheels = node.rows("wheels");
assert.strictEqual(wheels.count, 2);
assert.strictEqual(wheels.rows[0].key, "left");
assert.strictEqual(wheels.rows[1].speed, 2);
assert.strictEqual(node.props.wheels.left.key, undefined);

node.set("counts", { a: 1, b: 2 });
var counts = node.rows("counts");
assert.strictEqual(counts.count, 2);
assert.strictEqual(counts.rows[0].key, "a");
assert.strictEqual(counts.rows[0].value, 1);

node.set("wheels", {});
assert.strictEqual(node.rows("wheels").count, 0);

console.log("runtime defaults OK");
