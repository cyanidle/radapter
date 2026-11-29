(function(global) {
  "use strict";

  /// The qmlcore runtime: the component registry plus a node tree with
  /// properties, one-way bindings and signals. The compiler emits factories
  /// (`__qc.def(name, function(__qc, node) { ... })`) that build against this
  /// surface; a page renderer walks the tree (`Node.attach` maps it to the
  /// DOM, the next slice).
  var defs = Object.create(null);

  /// Base types the compiler may emit without a definition: they are the
  /// runtime's own vocabulary, not components the page defines.
  var builtins = {
    Item: "div", Row: "div", Column: "div", Rectangle: "div",
    Text: "span", Image: "img", MouseArea: "div"
  };

  function Node(type, parent) {
    this.type = type;
    this.parent = parent || null;
    this.children = [];
    this.props = Object.create(null);
    this.signals = Object.create(null);
    this.bindings = Object.create(null);
    this.subs = [];
  }

  Node.prototype.ensure = function(key) {
    if (!(key in this.props)) this.props[key] = undefined;
  };

  function update(node, key, value) {
    node._define(key);
    node.props[key] = value;
    if (key === "text" && node.el) node.el.textContent = value;
    node.changed();
  }

  /// QML expressions read a property as `node.name`; the storage is `props`, so
  /// every property the node ever gets is also defined as an accessor on it.
  Node.prototype._define = function(key) {
    if (Object.prototype.hasOwnProperty.call(this, key)) return;
    if (typeof this[key] === "function") return;
    Object.defineProperty(this, key, {
      configurable: true,
      enumerable: true,
      get: function() { return this.props[key]; },
      set: function(value) { this.set(key, value); }
    });
  };

  Node.prototype.set = function(key, value) {
    if (this.props[key] === value) return;
    // an imperative write breaks the binding on that property, as in QML
    delete this.bindings[key];
    update(this, key, value);
  };

  Node.prototype.changed = function() {
    var subs = this.subs.slice();
    for (var i = 0; i < subs.length; ++i) subs[i]();
  };

  Node.prototype.emit = function(name) {
    var listeners = this.signals[name];
    if (!listeners) return;
    var args = Array.prototype.slice.call(arguments, 1);
    for (var i = 0; i < listeners.length; ++i) listeners[i].apply(null, args);
  };

  Node.prototype.attach = function(domParent) {
    var el = document.createElement(builtins[this.type] || "div");
    el.className = "qc-" + this.type;
    if (this.type === "Row") el.style.display = "flex";
    if (this.type === "Column") {
      el.style.display = "flex";
      el.style.flexDirection = "column";
    }
    this.el = el;
    if (typeof this.props.text === "string") el.textContent = this.props.text;
    for (var key in this.props) {
      if (key === "text" || key === "id") continue;
      if (typeof this.props[key] !== "object") el.style[key] = this.props[key];
    }
    domParent.appendChild(el);
    for (var i = 0; i < this.children.length; ++i) this.children[i].attach(el);
    return el;
  };

  var api = {
    def: function(name, factory) { defs[name] = factory; },

    create: function(name, parent) {
      var factory = defs[name];
      if (factory) return factory(api, parent);
      if (!builtins[name]) {
        throw new Error("qmlcore: unknown component '" + name + "'");
      }
      var node = new Node(name, parent);
      if (parent) parent.children.push(node);
      return node;
    },

    el: function(type, parent) { return api.create(type, parent); },

    prop: function(node, key, value) { node.set(key, value); },

    /// One-way binding; `deps` are the nodes the expression reads (its own node
    /// included), so any of their property changes re-evaluates it.
    bind: function(node, key, fn, deps) {
      var run = function() {
        if (node.bindings[key] !== run) return;
        var value = fn();
        if (node.props[key] === value) return;
        update(node, key, value);
      };
      node.bindings[key] = run;
      run();
      var list = (deps && deps.length) ? deps : [node];
      for (var i = 0; i < list.length; ++i) {
        if (list[i]) list[i].subs.push(run);
      }
    },

    signal: function(node, name) { node.signals[name] = node.signals[name] || []; },

    on: function(node, name, fn) {
      (node.signals[name] = node.signals[name] || []).push(fn);
    },

    /// Root of a standalone tree (the page entry point).
    component: function() { return new Node("Item", null); },

    /// Connect to a radapter json view hub (`webgui.lua`'s websocket): every
    /// incoming `{namespace: {key: value, ...}}` message updates that
    /// namespace's view, and `view.send(msg)` goes back over the same socket —
    /// the very object a desktop panel gets as `model` from the GuiModel.
    connect: function(url) {
      var views = Object.create(null);
      var socket = null;
      var retry = null;

      function view(name) {
        if (!views[name]) {
          var node = new Node("Model", null);
          node.send = function(msg) {
            if (socket && socket.readyState === 1) socket.send(JSON.stringify(msg));
          };
          views[name] = node;
        }
        return views[name];
      }

      function open() {
        socket = new WebSocket(url);
        socket.onmessage = function(event) {
          var msg;
          try { msg = JSON.parse(event.data); } catch (e) { return; }
          for (var name in msg) {
            var data = msg[name];
            if (!data || typeof data !== "object" || !views[name]) continue;
            for (var key in data) views[name].set(key, data[key]);
          }
        };
        socket.onclose = function() {
          socket = null;
          retry = setTimeout(open, 2000);
        };
      }

      open();
      return {
        view: view,
        close: function() {
          if (retry) clearTimeout(retry);
          if (socket) socket.close();
        }
      };
    }
  };

  global.__qc = api;
})(typeof globalThis !== "undefined" ? globalThis : this);
