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

console.log("runtime defaults OK");
