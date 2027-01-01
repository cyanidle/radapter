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
console.log("runtime defaults OK");
