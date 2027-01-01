(function(global) {
  "use strict";

  /// The qmlcore runtime: a QML node tree over the DOM, plus the component
  /// registry. The compiler emits factories
  /// (`__qc.def(name, function(__qc, parent) { ... })`) that build against this
  /// surface. The dialect is the subset Qt Quick also accepts, so the same .qml
  /// file is a desktop window (Qt Quick) and a browser page (this file):
  /// geometry follows QML's model (explicit sizes and anchors), it does not
  /// borrow the DOM's flow layout.
  var defs = Object.create(null);

  /// Base types the compiler may emit without a definition: they are the
  /// runtime's own vocabulary, not components the page defines.
  var builtins = {
    Item: "div", Row: "div", Column: "div", Rectangle: "div",
    Text: "div", TextInput: "input", Image: "img", MouseArea: "div",
    Flickable: "div", ScrollView: "div", Chart: "canvas", Canvas: "canvas",
    // a window is a page here: it fills the viewport and its content is the
    // document, so a file that is window-rooted (qml/Main.qml) mounts as-is
    Window: "div", ApplicationWindow: "div"
  };

  /// Types with no DOM element of their own: models, the repeater driving
  /// delegates from them, and timers.
  var invisible = { ListModel: true, Repeater: true, Timer: true, FileDialog: true };

  /// Correctness defaults for the generated DOM — not a look: a page theme (a
  /// later stylesheet, so it wins at equal specificity) decides how the GUI
  /// actually looks, and this must never need editing for that.
  var BASE_CSS = [
    "html, body { margin: 0; padding: 0; }",
    ".qc-Text, .qc-TextInput { font-family: inherit; font-size: inherit; }",
    ".qc-TextInput { background: inherit; padding: 0 4px; box-sizing: border-box; }",
    ".qc-Flickable > *, .qc-ScrollView > * { box-sizing: border-box; }"
  ].join("\n");

  var baseStyled = false;

  /// Insert the base rules as the FIRST stylesheet in the document, so a theme
  /// linked after the runtime (or authored in the page) overrides them.
  function baseStyles() {
    if (baseStyled || typeof document === "undefined" || !document.head) return;
    baseStyled = true;
    var style = document.createElement("style");
    style.id = "qc-base";
    style.textContent = BASE_CSS;
    document.head.insertBefore(style, document.head.firstChild);
  }

  function num(value) { return typeof value === "number" && isFinite(value) ? value : undefined; }

  /// Property equality: a NaN (a binding whose inputs are not resolvable yet)
  /// is the same value every time, otherwise such a binding would loop.
  function same(a, b) {
    if (a === b) return true;
    return typeof a === "number" && typeof b === "number" && isNaN(a) && isNaN(b);
  }

  function Node(type, parent) {
    this.type = type;
    this.parent = parent || null;
    this.children = [];
    this.props = Object.create(null);
    // a node is visible unless a binding says otherwise (an unresolved binding
    // yields undefined, which must hide the item, as `visible: false` would)
    this.props.visible = true;
    this.signals = Object.create(null);
    this.bindings = Object.create(null);
    this.subs = [];
    this.el = null;
    this._facades = Object.create(null);
    this._dirty = Object.create(null);
    this._box = { x: 0, y: 0, width: undefined, height: undefined };
    this._define("x");
    this._define("y");
    this._define("width");
    this._define("height");
    if (type === "Canvas") {
      var canvas = this;
      this.getContext = function(id) {
        var surface = canvas.paintSurface();
        return surface && surface.getContext ? surface.getContext(id) : null;
      };
      this.requestPaint = function() { canvas.paint(); };
    }
    if (type === "ListModel") this.initModel();
    if (type === "Timer") this.initTimer();
    if (type === "FileDialog") this.initFileDialog();
    if (parent) parent.children.push(this);
  }

  // ---- properties -----------------------------------------------------------

  /// The binding being evaluated. QML captures a dependency on every property
  /// an expression reads; a compiled dep list cannot, because a model object is
  /// handed to the page at runtime (`shell.model.tuner_params` depends on the
  /// model's own key, not on `shell`). So a read of any node's property inside a
  /// binding subscribes that node to it, exactly like QML does.
  var tracking = null;

  /// A component may name a property after the model API (a panel's `rows`).
  var shadowable = { rows: true, defaults: true };

  /// QML expressions read a property as `node.name`, and dotted names as
  /// `node.font.pixelSize`; storage is flat (`props["font.pixelSize"]`), so
  /// every property the node gets is also defined as an accessor.
  Node.prototype._define = function(key) {
    var dot = key.indexOf(".");
    if (dot < 0) {
      if (Object.prototype.hasOwnProperty.call(this, key)) return;
      if (typeof this[key] === "function" && !shadowable[key]) return;
      var self = this;
      Object.defineProperty(this, key, {
        configurable: true,
        enumerable: true,
        get: function() {
          if (tracking && self.subs.indexOf(tracking) < 0) self.subs.push(tracking);
          var binding = this.bindings[key];
          if (binding && this._dirty[key]) binding(true);
          var value = this.props[key];
          // `width`/`height`/`x`/`y` are what the layout resolved when no
          // explicit value or binding set them
          if (value === undefined && geometryKey(key)) return this._box[key];
          // a scrolling box reports what the DOM measured: `contentY` is where
          // it is scrolled, `contentHeight` the whole content
          if (value === undefined && this.el && (key === "contentY" || key === "contentHeight")) {
            if (key === "contentY") return this.el.scrollTop;
            return this._contentHeight !== undefined ? this._contentHeight : this.el.scrollHeight;
          }
          return value;
        },
        set: function(value) { this.set(key, value); }
      });
      return;
    }
    var head = key.slice(0, dot);
    if (Object.prototype.hasOwnProperty.call(this, head)) return;
    var self = this;
    Object.defineProperty(this, head, {
      configurable: true,
      enumerable: true,
      get: function() { return self._facade(head); },
      set: function(value) { self.set(head, value); }
    });
  };

  /// A dotted group (`font`, `anchors`, `border`) seen as one object, backed by
  /// the flat `"group.name"` keys.
  Node.prototype._facade = function(head) {
    var cached = this._facades[head];
    if (cached) return cached;
    var self = this;
    var prefix = head + ".";
    var facade = new Proxy({}, {
      get: function(target, key) {
        return typeof key === "string" ? self.props[prefix + key] : undefined;
      },
      set: function(target, key, value) {
        if (typeof key === "string") self.set(prefix + key, value);
        return true;
      },
      has: function(target, key) {
        return typeof key === "string" && (prefix + key) in self.props;
      }
    });
    this._facades[head] = facade;
    return facade;
  };

  Node.prototype.set = function(key, value) {
    var alias = this._aliases && this._aliases[key];
    if (alias) {
      alias.target.set(alias.key, value);
      return;
    }
    if (same(this.props[key], value)) {
      if (this.type === "Chart") this.drawChart();
      return;
    }
    // an imperative write breaks the binding on that property, as in QML
    delete this.bindings[key];
    this._define(key);
    this.props[key] = value;
    this.changed(key);
  };

  /// A write that keeps the binding on the property (the binding's own value).
  Node.prototype._assign = function(key, value) {
    var alias = this._aliases && this._aliases[key];
    if (alias) {
      alias.target.set(alias.key, value);
      return;
    }
    this._define(key);
    this.props[key] = value;
    this.changed(key);
  };

  function fillDefaults(current, value) {
    if (value === null || typeof value !== "object" || Array.isArray(value)) {
      return current === undefined ? value : current;
    }
    if (current !== undefined && (current === null || typeof current !== "object" || Array.isArray(current))) {
      return current;
    }
    var out = {};
    for (var key in current || {}) out[key] = current[key];
    for (var name in value) out[name] = fillDefaults(out[name], value[name]);
    return out;
  }

  Node.prototype.defaults = function(values) {
    if (!values || typeof values !== "object") throw new Error("model.defaults: object expected");
    for (var key in values) {
      var before = this.props[key];
      var merged = fillDefaults(before, values[key]);
      if (merged !== before) this._assign(key, merged);
    }
  };

  function toRows(value, keyField) {
    var ids = [];
    var rows = [];
    var asRow = function(raw) {
      return raw && typeof raw === "object" && !Array.isArray(raw) ? raw : { value: raw };
    };
    if (Array.isArray(value)) {
      for (var i = 0; i < value.length; i++) {
        var row = asRow(value[i]);
        ids.push(keyField && row[keyField] !== undefined ? String(row[keyField]) : String(i));
        rows.push(row);
      }
    } else if (value && typeof value === "object") {
      for (var k in value) {
        var mapped = asRow(value[k]);
        if (!("key" in mapped)) {
          var copy = {};
          for (var f in mapped) copy[f] = mapped[f];
          copy.key = k;
          mapped = copy;
        }
        ids.push(k);
        rows.push(mapped);
      }
    }
    return { ids: ids, rows: rows };
  }

  function sameIds(a, b) {
    if (a.length !== b.length) return false;
    for (var i = 0; i < a.length; ++i) if (a[i] !== b[i]) return false;
    return true;
  }

  function sameRow(a, b) {
    if (!a || !b || typeof a !== "object" || typeof b !== "object") return a === b;
    for (var k in a) if (!(k in b) || !same(a[k], b[k])) return false;
    for (var j in b) if (!(j in a)) return false;
    return true;
  }

  function setDelegateRow(delegate, row) {
    delegate.set("model", row);
    if (row && typeof row === "object") {
      for (var key in row) delegate.set(key, row[key]);
    }
  }

  /// The rows of one field as a model a Repeater can drive: the same rows the
  /// array form gave, but the row objects are updated in place when only their
  /// values moved, so a delegate under the operator's finger survives a push.
  function RowsModel(owner, field, keyField) {
    this.type = "Rows";
    this.field = field;
    this.keyField = keyField;
    this.rows = [];
    this.ids = [];
    this.subs = [];
    this.repeater = null;
    this.owner = owner;
  }

  RowsModel.prototype.sync = function(value) {
    var next = toRows(value, this.keyField);
    if (!sameIds(this.ids, next.ids)) {
      this.ids = next.ids;
      this.rows = next.rows;
      var subs = this.subs.slice();
      for (var i = 0; i < subs.length; ++i) subs[i]();
      return;
    }
    var delegates = this.repeater && this.repeater.delegates;
    for (var r = 0; r < next.rows.length; ++r) {
      if (sameRow(this.rows[r], next.rows[r])) continue;
      this.rows[r] = next.rows[r];
      if (delegates && delegates[r]) setDelegateRow(delegates[r], next.rows[r]);
    }
  };

  Object.defineProperty(RowsModel.prototype, "count", {
    configurable: true, enumerable: true, get: function() { return this.rows.length; }
  });

  Object.defineProperty(RowsModel.prototype, "length", {
    configurable: true, enumerable: true, get: function() { return this.rows.length; }
  });

  Node.prototype.rows = function(field, keyField) {
    this._define(field);
    keyField = keyField || "";
    if (!this._rowModels) this._rowModels = {};
    var model = this._rowModels[field];
    if (!model) {
      model = new RowsModel(this, field, keyField);
      this._rowModels[field] = model;
      model.sync(this[field]);
    } else if (model.keyField !== keyField) {
      console.warn("model.rows: '" + field + "' already has keyField '" + model.keyField +
                   "', ignoring '" + keyField + "'");
    }
    return model;
  };

  Node.prototype.changed = function(key) {
    if (key && this._rowModels && this._rowModels[key]) this._rowModels[key].sync(this.props[key]);
    if (this.type === "Repeater" && (key === "model" || key === "delegate")) this.rebuild();
    if (this.type === "Timer" && (key === "running" || key === "interval" || key === "repeat")) this.syncTimer();
    if (this.type === "Chart") this.drawChart();
    if (key === undefined || layoutKey(key)) this.requestLayout();
    else this.apply(key);
    var subs = this.subs.slice();
    for (var i = 0; i < subs.length; ++i) subs[i]();
    if (key && this.signals[key + "Changed"]) this.emit(key + "Changed", this.props[key]);
  };

  /// Evaluate this node's pending bindings (bindings are lazy, as in QML: a
  /// component is constructed before its parent hands it its properties).
  Node.prototype.flush = function() {
    for (var key in this._dirty) {
      if (!this._dirty[key]) continue;
      var binding = this.bindings[key];
      if (binding) binding(true);
    }
  };

  Node.prototype.emit = function(name) {
    var listeners = this.signals[name];
    if (!listeners) return;
    var args = Array.prototype.slice.call(arguments, 1);
    for (var i = 0; i < listeners.length; ++i) listeners[i].apply(this, args);
  };

  var LAYOUT_KEYS = { width: 1, height: 1, x: 1, y: 1, spacing: 1 };

  function geometryKey(key) {
    return key === "width" || key === "height" || key === "x" || key === "y";
  }

  function layoutKey(key) {
    if (LAYOUT_KEYS[key]) return true;
    return key.lastIndexOf("anchors.", 0) === 0;
  }

  // ---- rendering ------------------------------------------------------------

  /// Property -> DOM. Geometry, text content and the visual attributes of the
  /// base types; everything else is readable by bindings but has no rendering
  /// of its own.
  Node.prototype.apply = function(key) {
    var el = this.el;
    if (!el) return;
    var value = this.props[key];
    switch (key) {
    case "text":
      // only a Text renders text: an item may carry a `text` property of its own
      // (our Button's label), and textContent would wipe the children it is made of
      if (this.type === "TextInput") {
        if (el.value !== (value === undefined ? "" : String(value))) el.value = value === undefined ? "" : String(value);
      } else if (this.type === "Text") {
        el.textContent = value === undefined ? "" : String(value);
      }
      break;
    case "color":
      // a Rectangle's `color` is its fill; a Text's is the glyph colour; a
      // window's is the page background; any other item's is data for its own
      // children
      if (this.type === "Rectangle") el.style.backgroundColor = value;
      else if (this.type === "Text") el.style.color = value;
      else if (this.type === "Window" || this.type === "ApplicationWindow") {
        if (typeof document !== "undefined") document.body.style.backgroundColor = value;
      }
      break;
    case "title":
      // a window's title is the document's: the page shows one window
      if ((this.type === "Window" || this.type === "ApplicationWindow")
          && typeof document !== "undefined" && value !== undefined) {
        document.title = String(value);
      }
      break;
    case "font.pixelSize": el.style.fontSize = value + "px"; break;
    case "font.bold": el.style.fontWeight = value ? "bold" : "normal"; break;
    case "font.italic": el.style.fontStyle = value ? "italic" : "normal"; break;
    case "font.family": el.style.fontFamily = value; break;
    case "radius": el.style.borderRadius = value + "px"; break;
    case "border.width": el.style.borderWidth = value + "px"; if (value) el.style.borderStyle = "solid"; break;
    case "border.color": el.style.borderColor = value; break;
    case "opacity": el.style.opacity = value; break;
    case "visible": el.style.visibility = (value === undefined || !value) ? "hidden" : ""; break;
    case "focus":
      // a focusable item takes the keyboard when it appears (the page has one
      // document, so `Keys` handlers listen at the document level)
      if (value) {
        el.setAttribute("tabindex", "0");
        el.style.outline = "none";
      } else {
        el.removeAttribute("tabindex");
      }
      break;
    case "horizontalAlignment":
      el.style.textAlign = value === 1 ? "left" : (value === 2 ? "right" : "center");
      break;
    case "verticalAlignment":
      if (value === undefined) break;
      // a box taller than its glyphs: a flex container centres the text block
      el.style.display = "flex";
      el.style.alignItems = value === 32 ? "flex-start"
        : (value === 64 ? "flex-end" : "center");
      break;
    case "wrapMode": el.style.whiteSpace = value ? "pre-wrap" : "pre"; break;
    case "z": el.style.zIndex = value; break;
    case "clip": el.style.overflow = value ? "hidden" : ""; break;
    case "url": if (this.type === "Image" && value) el.src = value; break;
    case "objectName":
      // the name the GUI tests drive the desktop tree by; on the page it is a
      // CSS hook (`[data-qc-name="tgtSlider"]`)
      if (value === undefined) el.removeAttribute("data-qc-name");
      else el.setAttribute("data-qc-name", String(value));
      break;
    case "pressed":
      // a stylesheet can style the pressed state of any component that carries
      // the property (`Button.pressed`), instead of hard-coding it in QML
      if (value) el.classList.add("qc-pressed");
      else el.classList.remove("qc-pressed");
      break;
    case "selected":
      // … and the chosen one of a set (`Button.selected` on a tab), the same way
      if (value) el.classList.add("qc-selected");
      else el.classList.remove("qc-selected");
      break;
    case "enabled":
      // a disabled control takes no input, and a theme can grey it (`qc-disabled`)
      if (value === false) {
        el.style.pointerEvents = "none";
        el.classList.add("qc-disabled");
      } else {
        el.style.pointerEvents = "";
        el.classList.remove("qc-disabled");
      }
      break;
    case "contentY": if (this.el) this.el.scrollTop = num(value) || 0; break;
    case "cursorShape":
      if (value === undefined) break;
      el.style.cursor = value === 13 ? "pointer" : (value === 18 ? "grabbing" : "default");
      break;
    }
  };

  var rendering = false;
  var layoutPending = false;
  var layoutSuspend = 0;

  /// Run a block that changes many nodes (a delegate rebuild, building a
  /// subtree) without rendering after each one: the block asks for one layout
  /// when it is done, instead of the root re-rendering per property write.
  function suspendLayout(fn) {
    ++layoutSuspend;
    try {
      return fn();
    } finally {
      --layoutSuspend;
    }
  }

  Node.prototype.requestLayout = function() {
    var root = this;
    while (root.parent) root = root.parent;
    // a tree that is not attached yet has no geometry to compute (and its
    // bindings must not run before the parent has handed it its properties)
    if (!root.el) return;
    // a property change caused by the layout (or by a block that is building
    // the tree) is handled by another pass, not by a nested render
    if (rendering || layoutSuspend > 0) {
      layoutPending = true;
      return;
    }
    rendering = true;
    // at least two passes: an anchor may name a sibling that is laid out later
    // in the same pass
    var passes = 0;
    do {
      layoutPending = false;
      root.render();
      ++passes;
    } while ((passes < 2 || layoutPending) && passes < 16);
    rendering = false;
  };

  /// The size the node declares without a DOM measurement: its own width/height,
  /// anchors that span its parent, or (for Row/Column) the sum of the children's
  /// declared sizes.
  function declaredSize(node) {
    node.flush();
    var p = node.props;
    var w = num(p.width);
    var h = num(p.height);
    var own = node.type === "Row" || node.type === "Column";
    if (own) {
      var vertical = node.type === "Column";
      var spacing = num(p.spacing) || 0;
      var total = 0;
      var cross;
      var first = true;
      for (var i = 0; i < node.children.length; ++i) {
        var cs = declaredSize(node.children[i]);
        var main = vertical ? cs.height : cs.width;
        var other = vertical ? cs.width : cs.height;
        if (main === undefined) continue;
        total += (first ? 0 : spacing) + main;
        first = false;
        if (other !== undefined) cross = Math.max(cross === undefined ? 0 : cross, other);
      }
      if (w === undefined) w = vertical ? cross : total;
      if (h === undefined) h = vertical ? total : cross;
    }
    return { width: w, height: h };
  }

  /// The id table of the component this node belongs to (ids are
  /// component-scoped in QML, and an anchor may name a sibling by id).
  Node.prototype.componentIds = function() {
    var node = this;
    while (node) {
      if (node._ids) return node._ids;
      node = node.parent;
    }
    return null;
  };

  /// An id by name, looked up in this component and then in the components it
  /// lives in (a panel's anchor may name the panel that hosts the widget).
  Node.prototype.findId = function(name) {
    var node = this;
    while (node) {
      if (node._ids && node._ids[name]) return node._ids[name];
      node = node.parent;
    }
    return null;
  };

  Node.prototype.render = function() {
    this.flush();
    var p = this.props;
    var parentBox = this.parent ? this.parent._box : { width: undefined, height: undefined };
    var size = declaredSize(this);
    var width = size.width;
    var height = size.height;
    var x = num(p.x);
    var y = num(p.y);

    /// The edge of an anchor reference: "parent", "parent.bottom", or a
    /// sibling id ("speedChart.bottom"); a bare reference means the same edge.
    var self = this;
    var side = function (ref, name) { return anchorEdge(self, ref, name); };
    var left = side(p["anchors.left"], "left");
    var right = side(p["anchors.right"], "right");
    var top = side(p["anchors.top"], "top");
    var bottom = side(p["anchors.bottom"], "bottom");
    var hCenter = side(p["anchors.horizontalCenter"], "horizontalCenter");
    var vCenter = side(p["anchors.verticalCenter"], "verticalCenter");
    var fill = p["anchors.fill"];
    var centerIn = p["anchors.centerIn"];
    var lMargin = num(p["anchors.leftMargin"]) || 0;
    var rMargin = num(p["anchors.rightMargin"]) || 0;
    var tMargin = num(p["anchors.topMargin"]) || 0;
    var bMargin = num(p["anchors.bottomMargin"]) || 0;

    this._centerIn = null;
    if (fill !== undefined) {
      var fillBox = anchorBox(self, fill);
      if (fillBox) {
        var lm = num(p["anchors.leftMargin"]) || 0;
        var tm = num(p["anchors.topMargin"]) || 0;
        x = (fillBox.x || 0) + lm;
        y = (fillBox.y || 0) + tm;
        width = fillBox.width === undefined ? width : fillBox.width - lm - (num(p["anchors.rightMargin"]) || 0);
        height = fillBox.height === undefined ? height : fillBox.height - tm - (num(p["anchors.bottomMargin"]) || 0);
      }
    } else if (centerIn !== undefined) {
      var centerBox = anchorBox(self, centerIn);
      this._centerIn = centerBox || null;
      if (centerBox) {
        var ch = num(p["anchors.horizontalCenterOffset"]) || 0;
        var cv = num(p["anchors.verticalCenterOffset"]) || 0;
        if (width !== undefined) x = (centerBox.x || 0) + ((centerBox.width || 0) - width) / 2 + ch;
        if (height !== undefined) y = (centerBox.y || 0) + ((centerBox.height || 0) - height) / 2 + cv;
      }
    } else {
      if (left !== undefined) x = left + lMargin;
      if (top !== undefined) y = top + tMargin;
      if (left !== undefined && right !== undefined) {
        width = right - rMargin - (left + lMargin);
      } else if (right !== undefined && width !== undefined) {
        x = right - rMargin - width;
      }
      if (top !== undefined && bottom !== undefined) {
        height = bottom - bMargin - (top + tMargin);
      } else if (bottom !== undefined && height !== undefined) {
        y = bottom - bMargin - height;
      }
      if (hCenter !== undefined && width !== undefined) x = hCenter - width / 2;
      if (vCenter !== undefined && height !== undefined) y = vCenter - height / 2;
    }

    // An anchored item of auto size (a Text) has no size until it is measured:
    // remember the edge and resolve it in place(), after the measurement.
    this._autoBottom = (bottom !== undefined && height === undefined) ? bottom - bMargin : null;
    this._autoRight = (right !== undefined && width === undefined) ? right - rMargin : null;

    if (x === undefined) x = 0;
    if (y === undefined) y = 0;
    var prev = this._prevBox;
    this._box = { x: x, y: y, width: width, height: height };
    this._prevBox = this._box;
    if (this.el) this.place();
    if (!prev || prev.x !== x || prev.y !== y || prev.width !== width || prev.height !== height) {
      var dependents = this.subs.slice();
      for (var d = 0; d < dependents.length; ++d) dependents[d]();
    }

    if (this.type === "Row" || this.type === "Column") this.layoutChildren();
    for (var i = 0; i < this.children.length; ++i) this.children[i].render();
    // the children now have their final sizes: place them along the row/column
    if (this.type === "Row" || this.type === "Column") {
      this.layoutChildren();
      for (var c = 0; c < this.children.length; ++c) {
        if (!invisible[this.children[c].type] && this.children[c].el) this.children[c].place();
      }
    }
  };

  function edgeOf(box, line) {
    var w = box.width || 0;
    var h = box.height || 0;
    switch (line) {
    case "top": return box.y || 0;
    case "bottom": return (box.y || 0) + h;
    case "left": return box.x || 0;
    case "right": return (box.x || 0) + w;
    case "verticalCenter": return (box.y || 0) + h / 2;
    case "horizontalCenter": return (box.x || 0) + w / 2;
    default: return undefined;
    }
  }

  /// The box an anchor line refers to: the parent's, or a sibling's by id. A
  /// node's own box is stored relative to its parent, so the parent's box is
  /// seen at the origin (that is what an anchor inside it means).
  function anchorBox(node, ref) {
    if (ref === undefined) return null;
    var text = String(ref);
    var dot = text.lastIndexOf(".");
    var target = dot > 0 ? text.slice(0, dot) : text;
    if (target === "parent") {
      if (!node.parent) return null;
      var parent = node.parent._box;
      return { x: 0, y: 0, width: parent.width, height: parent.height };
    }
    var found = node.findId(target);
    if (!found) return null;
    // Every box is relative to its own parent, so an id has to be expressed in
    // the anchoring node's parent space: a sibling lands at its own box, an
    // ancestor (a component root anchoring its children to itself) at the
    // origin — anything else would count the chain twice.
    var base = node.parent ? absoluteOf(node.parent) : { x: 0, y: 0 };
    var box = absoluteOf(found);
    return { x: box.x - base.x, y: box.y - base.y,
             width: found._box.width, height: found._box.height };
  }

  /// A node's position on the page: the box offsets from the root down to it.
  function absoluteOf(node) {
    var x = 0;
    var y = 0;
    for (var n = node; n; n = n.parent) {
      x += n._box.x || 0;
      y += n._box.y || 0;
    }
    return { x: x, y: y };
  }

  function anchorEdge(node, ref, name) {
    if (ref === undefined) return undefined;
    var text = String(ref);
    var dot = text.lastIndexOf(".");
    var line = dot > 0 ? text.slice(dot + 1) : name;
    var box = anchorBox(node, ref);
    return box ? edgeOf(box, line) : undefined;
  }

  Node.prototype.place = function() {
    var el = this.el;
    var box = this._box;
    el.style.position = "absolute";
    el.style.left = (box.x || 0) + "px";
    el.style.top = (box.y || 0) + "px";
    if (box.width !== undefined) el.style.width = box.width + "px";
    if (box.height !== undefined) el.style.height = box.height + "px";
    if (this.type === "Text" && box.width === undefined) box.width = el.offsetWidth;
    if (this.type === "Text" && box.height === undefined) box.height = el.offsetHeight;
    if (this._centerIn && (this.props.width === undefined || this.props.height === undefined)) {
      var cb = this._centerIn;
      box.x = (cb.x || 0) + ((cb.width || 0) - (box.width || 0)) / 2;
      box.y = (cb.y || 0) + ((cb.height || 0) - (box.height || 0)) / 2;
      el.style.left = box.x + "px";
      el.style.top = box.y + "px";
    }
    if (this._autoBottom !== null && this._autoBottom !== undefined) {
      box.y = this._autoBottom - (box.height || 0);
      el.style.top = box.y + "px";
    }
    if (this._autoRight !== null && this._autoRight !== undefined) {
      box.x = this._autoRight - (box.width || 0);
      el.style.left = box.x + "px";
    }
    if (this.type === "Canvas" || this.type === "Chart") this.paint();
    // A scrolling box measures its content here and tells whoever binds
    // `contentHeight`: the DOM has no property change of its own to observe.
    if (this.type === "Flickable" || this.type === "ScrollView") {
      var measured = el.scrollHeight;
      if (this._contentHeight !== measured) {
        this._contentHeight = measured;
        var subs = this.subs.slice();
        for (var d = 0; d < subs.length; ++d) subs[d]();
      }
    }
  };

  /// A canvas repaints through its `onPaint` handler, exactly like Qt Quick's
  /// Canvas: the handler reads `getContext("2d")` and draws.
  Node.prototype.paint = function() {
    var el = this.paintSurface();
    if (!el || !el.getContext) return;
    var width = Math.round(this._box.width || 0);
    var height = Math.round(this._box.height || 0);
    if (width <= 0 || height <= 0) return;
    if (el.width !== width) el.width = width;
    if (el.height !== height) el.height = height;
    if (this.type === "Chart") {
      this.drawChart();
      return;
    }
    this.emit("paint");
  };

  Node.prototype.layoutChildren = function() {
    var vertical = this.type === "Column";
    var spacing = num(this.props.spacing) || 0;
    var cursor = 0;
    for (var i = 0; i < this.children.length; ++i) {
      var child = this.children[i];
      if (invisible[child.type]) continue;
      var box = child._box;
      var main = vertical ? box.height : box.width;
      var x = vertical ? box.x : cursor;
      var y = vertical ? cursor : box.y;
      child._box = { x: x, y: y, width: box.width, height: box.height };
      if (main !== undefined) cursor += main + spacing;
    }
  };

  function domParentOf(node) {
    var owner = node;
    while (owner) {
      if (owner.el) return owner.el;
      owner = owner.parent;
    }
    return document.body;
  }

  /// The entry point that builds a subtree's DOM and lays the page out once:
  /// a layout request per node would render the whole root again for every
  /// element a delegate brings (recreating the tuner's parameter list did
  /// exactly that — thousands of full passes for one rebuild).
  Node.prototype.attach = function(domParent) {
    var self = this;
    suspendLayout(function() { self.attachTree(domParent); });
    this.requestLayout();
    return this.el;
  };

  Node.prototype.attachTree = function(domParent) {
    if (invisible[this.type]) {
      for (var m = 0; m < this.children.length; ++m) this.children[m].attachTree(domParent);
      return null;
    }
    this.ensureDom(domParent);
    for (var i = 0; i < this.children.length; ++i) this.children[i].attachTree(this.el || domParentOf(this));
    this.runCompleted();
    if (this.props.focus === true && this.el && this.el.focus) this.el.focus();
    return this.el;
  };

  Node.prototype.ensureDom = function(domParent) {
    if (invisible[this.type] || this.el) return;
    baseStyles();
    var tag = builtins[this.type] || "div";
    var el = document.createElement(tag);
    // a component instance also carries its own name, so a stylesheet can target
    // a whole widget class (`.qc-c-Button`) instead of its internals
    el.className = "qc-" + this.type + (this.componentClass ? " " + this.componentClass : "");
    if (tag === "div") {
      el.style.boxSizing = "border-box";
      el.style.margin = "0";
      el.style.padding = "0";
    }
    if (this.type === "Text") el.style.whiteSpace = "pre";
    if (this.type === "TextInput") el.style.border = "1px solid transparent";
    if (this.type === "Flickable" || this.type === "ScrollView") el.style.overflow = "auto";
    if (tag === "canvas") {
      // A canvas is a bitmap: the browser neither lays out nor hit-tests what is
      // inside the element, and in Qt Quick the items a Canvas holds are ordinary
      // children drawn on top of it (the nav panel's MouseArea is one). So the
      // item's element is a wrapper that fills the canvas area, and the canvas
      // itself sits inside it — children attach to the wrapper, above the paint.
      var surface = el;
      el = document.createElement("div");
      el.className = surface.className;
      el.style.boxSizing = "border-box";
      el.style.overflow = "hidden";
      surface.style.display = "block";
      surface.style.width = "100%";
      surface.style.height = "100%";
      el.appendChild(surface);
      this.surface = surface;
      surface.width = num(this.props.width) || 0;
      surface.height = num(this.props.height) || 0;
    }
    this.el = el;
    for (var key in this.props) this.apply(key);
    if (domParent) domParent.appendChild(el);
    this.wire();
  };

  /// The element a canvas-like item paints into (its wrapper is `el`).
  Node.prototype.paintSurface = function() {
    return this.surface || this.el;
  };

  // ---- signals of the built-in input types ----------------------------------

  /// A Qt-shaped mouse event: the button mask, the modifiers, the position in
  /// the area and `accepted` (a handler that takes an event stops the rest).
  function mouseOf(node, event, kind) {
    var button = event.button === 2 ? 2 : (event.button === 1 ? 4 : 1);
    var modifiers = 0;
    if (event.shiftKey) modifiers |= 0x02000000;
    if (event.ctrlKey) modifiers |= 0x04000000;
    if (event.altKey) modifiers |= 0x08000000;
    return {
      x: event.offsetX, y: event.offsetY, button: button, buttons: event.buttons | 0,
      modifiers: modifiers, accepted: false, kind: kind, source: node
    };
  }

  function maskOf(event) {
    return event.button === 2 ? 2 : (event.button === 1 ? 4 : 1);
  }

  Node.prototype.wire = function() {
    var self = this;
    var el = this.el;
    if (this.type === "MouseArea") {
      var release = function(event) {
        if (!self.props.pressed) return;
        self.set("pressed", false);
        self.set("pressedButtons", 0);
        self.emit("pressedChanged");
        var mouse = event ? mouseOf(self, event, "released") : null;
        self.emit("released", mouse);
      };
      var move = function(event, kind) {
        self.set("mouseX", event.offsetX);
        self.set("mouseY", event.offsetY);
        var mouse = mouseOf(self, event, kind || "positionChanged");
        self.emit(kind || "positionChanged", mouse);
      };
      el.addEventListener("mousedown", function(event) {
        var accepted = self.props.acceptedButtons;
        var mask = maskOf(event);
        if (accepted !== undefined && (accepted & mask) === 0) return;
        self.set("mouseX", event.offsetX);
        self.set("mouseY", event.offsetY);
        self.set("pressed", true);
        self.set("pressedButtons", mask);
        self.emit("pressedChanged");
        self.emit("pressed", mouseOf(self, event, "pressed"));
      });
      el.addEventListener("mouseup", release);
      document.addEventListener("mouseup", release);
      el.addEventListener("mousemove", function(event) { move(event); });
      el.addEventListener("mouseenter", function() {
        if (!self.props.hoverEnabled) return;
        self.set("containsMouse", true);
        self.emit("containsMouseChanged");
      });
      el.addEventListener("mouseleave", function() {
        if (!self.props.hoverEnabled) return;
        self.set("containsMouse", false);
        self.emit("containsMouseChanged");
      });
      el.addEventListener("contextmenu", function(event) { event.preventDefault(); });
      el.addEventListener("click", function(event) {
        self.set("mouseX", event.offsetX);
        self.set("mouseY", event.offsetY);
        self.emit("clicked", mouseOf(self, event, "clicked"));
      });
      el.addEventListener("wheel", function(event) {
        event.preventDefault();
        var wheel = mouseOf(self, event, "wheel");
        wheel.angleDelta = { x: -event.deltaX, y: -event.deltaY };
        self.emit("wheel", wheel);
        if (wheel.accepted) event.preventDefault();
      }, { passive: false });
      el.style.cursor = "pointer";
    } else if (this.type === "TextInput") {
      el.addEventListener("input", function() {
        self.set("text", el.value);
        self.emit("textEdited");
      });
      el.addEventListener("keydown", function(event) {
        if (event.keyCode === 13) {
          event.preventDefault();
          self.emit("accepted");
        }
      });
    }
  };

  // ---- keyboard ---------------------------------------------------------------

  /// The Qt key codes a shared source compares `event.key` against.
  (function() {
    var keys = {
      Key_Escape: 0x01000000, Key_Tab: 0x01000001, Key_Backtab: 0x01000002,
      Key_Backspace: 0x01000003, Key_Return: 0x01000004, Key_Enter: 0x01000005,
      Key_Insert: 0x01000006, Key_Delete: 0x01000007, Key_Pause: 0x01000008,
      Key_Home: 0x01000010, Key_End: 0x01000011,
      Key_Left: 0x01000012, Key_Up: 0x01000013, Key_Right: 0x01000014, Key_Down: 0x01000015,
      Key_PageUp: 0x01000016, Key_PageDown: 0x01000017,
      Key_Space: 0x20, NoModifier: 0, ShiftModifier: 0x02000000,
      ControlModifier: 0x04000000, AltModifier: 0x08000000,
      LeftButton: 1, RightButton: 2, MiddleButton: 4,
      ArrowCursor: 0, PointingHandCursor: 13, ClosedHandCursor: 18
    };
    for (var c = 0; c < 26; ++c) keys["Key_" + String.fromCharCode(65 + c)] = 65 + c;
    for (var d = 0; d < 10; ++d) keys["Key_" + d] = 48 + d;
    keys.rgba = function(r, g, b, a) {
      return "rgba(" + Math.round(r * 255) + "," + Math.round(g * 255) + ","
        + Math.round(b * 255) + "," + (a === undefined ? 1 : a) + ")";
    };
    global.Qt = keys;
  })();

  /// The Qt key code of a DOM keyboard event (letters are uppercase ASCII, as in
  /// Qt; the named keys carry Qt's 0x010000xx block).
  function qtKey(event) {
    var named = {
      "ArrowLeft": 0x01000012, "ArrowUp": 0x01000013, "ArrowRight": 0x01000014,
      "ArrowDown": 0x01000015, "Escape": 0x01000000, "Tab": 0x01000001,
      "Backspace": 0x01000003, "Enter": 0x01000004, "Delete": 0x01000007,
      "Home": 0x01000010, "End": 0x01000011, "PageUp": 0x01000016,
      "PageDown": 0x01000017, " ": 0x20
    };
    var key = event.key || "";
    if (named[key] !== undefined) return named[key];
    if (key.length === 1) {
      var up = key.toUpperCase();
      if (up >= "A" && up <= "Z") return up.charCodeAt(0);
      if (key >= "0" && key <= "9") return key.charCodeAt(0);
    }
    return event.keyCode || 0;
  }

  /// The nodes that asked for keyboard events, in registration order.
  var keyNodes = [];
  var keyWired = false;

  function keyboardEvent(event, kind) {
    var target = event.target;
    // a field keeps what was typed into it: the page has one document, while a
    // window has one focus scope per item
    if (target && (target.tagName === "INPUT" || target.tagName === "TEXTAREA")) return null;
    var active = document.activeElement;
    if (active && (active.tagName === "INPUT" || active.tagName === "TEXTAREA")) return null;
    var modifiers = 0;
    if (event.shiftKey) modifiers |= 0x02000000;
    if (event.ctrlKey) modifiers |= 0x04000000;
    if (event.altKey) modifiers |= 0x08000000;
    return {
      key: qtKey(event), text: event.key || "", kind: kind,
      isAutoRepeat: event.repeat === true, modifiers: modifiers, accepted: false
    };
  }

  function wireKeyboard() {
    if (keyWired || typeof document === "undefined" || !document.addEventListener) return;
    keyWired = true;
    var deliver = function(kind) {
      return function(event) {
        if (!keyNodes.length) return;
        var kev = keyboardEvent(event, kind);
        if (!kev) return;
        var nodes = keyNodes.slice();
        for (var i = 0; i < nodes.length; ++i) {
          var handlers = (nodes[i].keyHandlers || {})[kind];
          if (!handlers) continue;
          for (var h = 0; h < handlers.length; ++h) {
            handlers[h](kev);
            if (kev.accepted) {
              event.preventDefault();
              return;
            }
          }
        }
      };
    };
    document.addEventListener("keydown", deliver("pressed"));
    document.addEventListener("keyup", deliver("released"));
  }

  // ---- binary payloads over the json hub --------------------------------------

  /// A `{__bytes: "<base64>"}` object is an ArrayBuffer on arrival and an
  /// ArrayBuffer goes out the same way: the desktop bridge carries QByteArray
  /// natively, and a page has only JSON, so the conversion lives here rather
  /// than in every panel that moves a costmap, a scan or a map image.
  function b64ToBytes(text) {
    var clean = String(text).replace(/[^A-Za-z0-9+/]/g, "");
    var out = new Uint8Array(Math.floor(clean.length * 3 / 4));
    var at = 0;
    var buffer = 0, bits = 0;
    for (var i = 0; i < clean.length; ++i) {
      var ch = clean.charCodeAt(i);
      var v = ch >= 65 && ch <= 90 ? ch - 65
        : ch >= 97 && ch <= 122 ? ch - 71
        : ch >= 48 && ch <= 57 ? ch + 4
        : ch === 43 ? 62 : 63;
      buffer = (buffer << 6) | v;
      bits += 6;
      if (bits >= 8) {
        bits -= 8;
        if (at < out.length) out[at++] = (buffer >> bits) & 0xff;
      }
    }
    return out.buffer;
  }

  function bytesToB64(buffer) {
    var bytes = buffer instanceof Uint8Array ? buffer : new Uint8Array(buffer);
    var alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    var out = "";
    for (var i = 0; i < bytes.length; i += 3) {
      var b1 = bytes[i];
      var b2 = i + 1 < bytes.length ? bytes[i + 1] : 0;
      var b3 = i + 2 < bytes.length ? bytes[i + 2] : 0;
      out += alphabet[b1 >> 2];
      out += alphabet[((b1 & 3) << 4) | (b2 >> 4)];
      out += i + 1 < bytes.length ? alphabet[((b2 & 15) << 2) | (b3 >> 6)] : "=";
      out += i + 2 < bytes.length ? alphabet[b3 & 63] : "=";
    }
    return out;
  }

  function isBytes(value) {
    return value instanceof ArrayBuffer || (typeof Uint8Array !== "undefined" && value instanceof Uint8Array);
  }

  /// Incoming JSON → JS: `{__bytes}` becomes an ArrayBuffer (recursively).
  function inflate(value) {
    if (!value || typeof value !== "object") return value;
    if (typeof value.__bytes === "string") return b64ToBytes(value.__bytes);
    if (Array.isArray(value)) {
      for (var i = 0; i < value.length; ++i) value[i] = inflate(value[i]);
      return value;
    }
    for (var key in value) value[key] = inflate(value[key]);
    return value;
  }

  /// Outgoing JS → JSON: a binary buffer becomes `{__bytes}` (recursively), and
  /// so does a `file:///` URL a file dialog picked on this page — the host has
  /// no access to that file, the bytes are what it asked for.
  function deflate(value) {
    if (isBytes(value)) return { __bytes: bytesToB64(value) };
    if (typeof value === "string") {
      var picked = dialogFiles[value];
      return picked ? { __bytes: bytesToB64(picked) } : value;
    }
    if (!value || typeof value !== "object") return value;
    if (Array.isArray(value)) {
      for (var i = 0; i < value.length; ++i) value[i] = deflate(value[i]);
      return value;
    }
    for (var key in value) value[key] = deflate(value[key]);
    return value;
  }

  // ---- file dialogs ---------------------------------------------------------

  /// `FileDialog` without a desktop: an OpenFile dialog is the browser's file
  /// picker and its chosen content is remembered under the `file:///` URL the
  /// QML reads (`selectedFile`), so a message that names that URL can travel to
  /// a host with no access to it (the hub carries the bytes); a SaveFile dialog
  /// asks for the name only — the payload is downloaded by whoever produces it.
  /// A native window uses the real dialog: this file is the same either way.
  var dialogFiles = Object.create(null);

  /// The bytes behind a file-dialog URL, when the page picked them.
  function fileBytes(url) {
    return dialogFiles[String(url)] || null;
  }

  Node.prototype.initFileDialog = function() {
    var self = this;
    this.open = function() {
      var save = (self.props.fileMode | 0) === 2;   // FileDialog.SaveFile
      if (save) {
        var name = self.props.defaultSuffix ? "map." + self.props.defaultSuffix : "file";
        var chosen = global.prompt ? global.prompt(String(self.props.title || ""), name) : null;
        if (chosen === null || chosen === undefined) {
          self.emit("rejected");
          return;
        }
        self.set("selectedFile", "file:///" + chosen);
        self.emit("accepted");
        return;
      }
      var input = document.createElement("input");
      input.type = "file";
      input.style.display = "none";
      var accept = "";
      var filters = self.props.nameFilters;
      if (filters && filters.length) {
        for (var i = 0; i < filters.length; ++i) {
          var pattern = String(filters[i]).match(/\(([^)]+)\)/);
          if (pattern) {
            var parts = pattern[1].split(/[ ,]+/);
            for (var p = 0; p < parts.length; ++p) {
              if (parts[p].indexOf("*") === 0) accept += (accept ? "," : "") + parts[p];
            }
          }
        }
      }
      if (accept) input.accept = accept;
      input.addEventListener("change", function() {
        var file = input.files && input.files[0];
        if (!file) {
          self.emit("rejected");
          return;
        }
        var url = "file:///" + file.name;
        var reader = new global.FileReader();
        reader.onload = function() {
          dialogFiles[url] = reader.result;
          self.set("selectedFile", url);
          self.emit("accepted");
        };
        reader.readAsArrayBuffer(file);
      });
      document.body.appendChild(input);
      input.click();
    };
  };

  // ---- models and repeaters ------------------------------------------------

  Node.prototype.initModel = function() {
    var self = this;
    this.rows = [];
    this.assign = function(rows) {
      self.rows = (rows || []).slice();
      self.emit("changed");
      self.changed("model");
    };
    this.clear = function() {
      self.rows = [];
      self.emit("changed");
      self.changed("model");
    };
    this.append = function(row) {
      self.rows.push(row);
      self.emit("changed");
      self.changed("model");
    };
    /// `ListModel.setProperty(index, name, value)` — the Qt API a panel uses to
    /// update a row in place: a value echo must not rebuild the delegates, or the
    /// slider under the operator's finger is destroyed and comes back at the
    /// echoed value (which reads as the drag sticking).
    this.setProperty = function(index, name, value) {
      var row = self.rows[index];
      if (!row || typeof row !== "object" || row[name] === value) return;
      var next = {};
      for (var key in row) next[key] = row[key];
      next[name] = value;
      self.rows[index] = next;
      var rep = self.repeater;
      if (rep && rep.delegates && rep.delegates[index]) rep.delegates[index].set("model", next);
      self.emit("changed");
    };
    this.get = function(index) { return self.rows[index]; };
    Object.defineProperty(this, "count", {
      configurable: true, enumerable: true, get: function() { return self.rows.length; }
    });
  };

  // ---- timers ---------------------------------------------------------------

  /// `Timer`: `interval`, `running`, `repeat` (default false, as in QML) and the
  /// `triggered` signal — a shared source drives a stream of commands with it,
  /// and the page has no other clock of its own.
  Node.prototype.initTimer = function() {
    var self = this;
    this._timer = null;
    this.syncTimer = function() {
      if (this._timer !== null) {
        clearInterval(this._timer);
        clearTimeout(this._timer);
        this._timer = null;
      }
      if (this.props.running !== true) return;
      var interval = Math.max(0, num(this.props.interval) || 0);
      if (this.props.repeat === true) {
        this._timer = setInterval(function() { self.emit("triggered"); }, interval);
      } else {
        this._timer = setTimeout(function() {
          self._timer = null;
          self.set("running", false);
          self.emit("triggered");
        }, interval);
      }
    };
  };

  Node.prototype.rebuild = function() {
    var self = this;
    suspendLayout(function() { self.rebuildRows(); });
    this.requestLayout();
  };

  Node.prototype.rebuildRows = function() {
    this.flush();
    var model = this.props.model;
    var delegate = this.props.delegate;
    var owner = this.parent;
    if (!owner || !delegate) return;
    if (model && (model.type === "ListModel" || model.type === "Rows") && this.modelModel !== model) {
      var self = this;
      this.modelModel = model;
      this.modelSub = function() { self.rebuild(); };
      model.subs.push(this.modelSub);
      // an in-place row update reaches its delegates through the repeater
      model.repeater = this;
    }
    if (this.delegates) {
      for (var d = 0; d < this.delegates.length; ++d) removeNode(this.delegates[d], owner);
    }
    this.delegates = [];
    var rows = [];
    if (model && model.rows && model.type !== undefined) rows = model.rows;
    else if (model && typeof model.length === "number") rows = Array.prototype.slice.call(model);
    else if (typeof model === "number") {
      for (var n = 0; n < model; ++n) rows.push(n);
    }
    for (var r = 0; r < rows.length; ++r) {
      var root = delegate.create(owner);
      var row = rows[r];
      root.set("index", r);
      root.set("model", row);
      if (row && typeof row === "object") {
        for (var key in row) root.set(key, row[key]);
      }
      this.delegates.push(root);
      root.attachTree(domParentOf(owner));
    }
  };

  function removeNode(node, owner) {
    var index = owner.children.indexOf(node);
    if (index >= 0) owner.children.splice(index, 1);
    if (node.el && node.el.parentNode) node.el.parentNode.removeChild(node.el);
  }

  // ---- the chart ------------------------------------------------------------

  /// A chart drawn into a canvas: the same `samples`/`series`/`title` surface
  /// the desktop shell's QtCharts component exposes.
  Node.prototype.drawChart = function() {
    var el = this.paintSurface();
    if (!el || el.tagName !== "CANVAS") return;
    var width = num(this.props.width) || el.width || 100;
    var height = num(this.props.height) || el.height || 100;
    if (el.width !== width) el.width = width;
    if (el.height !== height) el.height = height;
    var ctx = el.getContext("2d");
    if (!ctx) return;
    ctx.clearRect(0, 0, width, height);
    ctx.fillStyle = "#ffffff";
    ctx.fillRect(0, 0, width, height);
    var samples = this.props.samples || [];
    var series = this.props.series || [];
    var windowS = num(this.props.windowS) || 20;
    var pad = 6;
    var top = pad;
    var title = this.props.title;
    if (title) {
      ctx.fillStyle = "#333333";
      ctx.font = "12px sans-serif";
      ctx.fillText(String(title), pad, 14);
      top = 22;
    }
    var plotW = Math.max(1, width - 2 * pad);
    var plotH = Math.max(1, height - top - pad);
    var tMax = 0;
    for (var i = 0; i < samples.length; ++i) tMax = Math.max(tMax, samples[i].t || 0);
    var tMin = tMax - windowS;
    var vMax = 1;
    for (var s = 0; s < series.length; ++s)
      for (var k = 0; k < samples.length; ++k)
        vMax = Math.max(vMax, Math.abs(samples[k][series[s].key] || 0));
    ctx.strokeStyle = "#e4e7ea";
    ctx.lineWidth = 1;
    for (var g = 0; g <= 4; ++g) {
      var gy = top + plotH * g / 4;
      ctx.beginPath();
      ctx.moveTo(pad, gy);
      ctx.lineTo(pad + plotW, gy);
      ctx.stroke();
    }
    for (var si = 0; si < series.length; ++si) {
      var spec = series[si];
      ctx.strokeStyle = spec.color || "#2c7fb8";
      ctx.lineWidth = spec.width || 1;
      ctx.setLineDash(spec.dash ? [4, 3] : []);
      ctx.beginPath();
      var started = false;
      for (var p = 0; p < samples.length; ++p) {
        var sample = samples[p];
        if (!sample || sample.t === undefined || sample.t < tMin) continue;
        var value = sample[spec.key];
        if (typeof value !== "number") continue;
        var px = pad + plotW * (sample.t - tMin) / windowS;
        var py = top + plotH * (1 - (value / vMax + 1) / 2);
        if (!started) { ctx.moveTo(px, py); started = true; }
        else ctx.lineTo(px, py);
      }
      ctx.stroke();
    }
    ctx.setLineDash([]);
    var lx = pad + 6;
    ctx.font = "11px sans-serif";
    for (var lb = 0; lb < series.length; ++lb) {
      if (!series[lb].label) continue;
      ctx.fillStyle = series[lb].color || "#2c7fb8";
      ctx.fillRect(lx, top + 4, 10, 3);
      ctx.fillStyle = "#555555";
      ctx.fillText(String(series[lb].label), lx + 14, top + 11);
      lx += 14 + ctx.measureText(String(series[lb].label)).width + 12;
    }
  };

  Node.prototype.runCompleted = function() {
    if (this.completedHandlers) {
      var handlers = this.completedHandlers;
      this.completedHandlers = null;
      for (var i = 0; i < handlers.length; ++i) handlers[i].call(this);
    }
    for (var c = 0; c < this.children.length; ++c) this.children[c].runCompleted();
  };

  var api = {
    def: function(name, factory) { defs[name] = factory; },

    create: function(name, parent) {
      var factory = defs[name];
      if (factory) {
        var node = factory(api, parent);
        // the instance answers to its component's name in CSS (see ensureDom)
        if (node) node.componentClass = "qc-c-" + name;
        return node;
      }
      if (!builtins[name] && !invisible[name]) {
        throw new Error("qmlcore: unknown component '" + name + "'");
      }
      return new Node(name, parent);
    },

    el: function(type, parent) { return api.create(type, parent); },

    /// The component's id table: what an anchor marker (`speedChart.top`)
    /// resolves to when the tree is laid out.
    ids: function(node, table) { node._ids = table; },

    prop: function(node, key, value) { node.set(key, value); },

    /// A component-valued property (`delegate: ParamRow { ... }`): the factory
    /// runs once per instantiation, with the repeater's parent as the parent.
    comp: function(factory) {
      return { create: function(parent) { return factory(api, parent); } };
    },

    /// Hand the page a file: the host produced bytes (a dumped map) and a
    /// browser cannot write a path, so it saves them under the given name. The
    /// counterpart of FileDialog's emulation — a namespace's `download` key is
    /// that call (`{download = {name, data}}`), which a native window never
    /// sees because it writes the file itself.
    saveFile: function(name, data) {
      if (typeof document === "undefined" || typeof Blob === "undefined") return;
      var url = URL.createObjectURL(new Blob([data], { type: "application/octet-stream" }));
      var link = document.createElement("a");
      link.href = url;
      link.download = String(name);
      document.body.appendChild(link);
      link.click();
      document.body.removeChild(link);
      setTimeout(function() { URL.revokeObjectURL(url); }, 0);
    },

    /// One-way binding; `deps` are the nodes the expression reads (its own node
    /// included), so any of their property changes re-evaluates it.
    bind: function(node, key, fn, deps) {
      // `force` evaluates a binding that has not been evaluated yet; a plain
      // notification only re-runs a live one (a pending binding reads the fresh
      // values once, when something finally reads it).
      var run = function(force) {
        if (node.bindings[key] !== run) return;
        if (run.pending && !force) return;
        if (run.running) return;
        run.running = true;
        run.pending = false;
        delete node._dirty[key];
        var previous = tracking;
        tracking = run;
        var value;
        try {
          value = fn();
        } finally {
          tracking = previous;
          run.running = false;
        }
        if (same(node.props[key], value)) return;
        node._assign(key, value);
      };
      node.bindings[key] = run;
      node._define(key);
      node._dirty[key] = true;
      run.pending = true;
      // A binding whose expression reads nothing is a constant: it evaluates
      // once and is never re-run (a fresh `[]`/`{}` must not re-trigger it).
      var list = (deps && deps.length) ? deps : [];
      for (var i = 0; i < list.length; ++i) {
        if (list[i] === "@parent") {
          var owner = node.parent;
          if (owner) owner.subs.push(run);
        } else if (list[i]) {
          list[i].subs.push(run);
        }
      }
    },

    signal: function(node, name) {
      node.signals[name] = node.signals[name] || [];
      if (!(name in node)) {
        node[name] = function() {
          node.emit.apply(node, [name].concat(Array.prototype.slice.call(arguments)));
        };
      }
    },

    /// `property alias text: input.text` — the property of the node, read and
    /// written through another node's property.
    alias: function(node, key, target, targetKey) {
      (node._aliases = node._aliases || Object.create(null))[key] = { target: target, key: targetKey };
      Object.defineProperty(node, key, {
        configurable: true,
        enumerable: true,
        get: function() { return target.props[targetKey]; },
        set: function(value) { target.set(targetKey, value); }
      });
      target.subs.push(function() {
        var subs = node.subs.slice();
        for (var i = 0; i < subs.length; ++i) subs[i]();
      });
    },

    on: function(node, name, fn) {
      (node.signals[name] = node.signals[name] || []).push(fn);
    },

    /// `Keys.onPressed` / `Keys.onReleased`: the page delivers DOM keyboard
    /// events to every node that asked for them, with Qt's key codes, so a
    /// shared source reads exactly like it does in a native window.
    keys: function(node, kind, fn) {
      wireKeyboard();
      (node.keyHandlers = node.keyHandlers || {});
      (node.keyHandlers[kind] = node.keyHandlers[kind] || []).push(fn);
      if (keyNodes.indexOf(node) < 0) keyNodes.push(node);
    },

    /// `Component.onCompleted`: runs once the tree is attached, as in QML.
    onCompleted: function(node, fn) {
      (node.completedHandlers = node.completedHandlers || []).push(fn);
    },

    /// Root of a standalone tree (the page entry point).
    component: function() { return new Node("Item", null); },

    /// A text lookup over a pushed `{ru: {key: text}, en: {key: text}}` table:
    /// the chrome strings arrive from the model, so the page carries no table of
    /// its own and the desktop and the browser read the very same entries.
    lookup: function(strings, lang) {
      var tables = strings || {};
      var table = tables[lang] || tables.en || {};
      var fallback = tables.en || {};
      return {
        lang: lang,
        t: function(key) {
          var text = table[key];
          if (text === undefined) text = fallback[key];
          return text === undefined ? key : text;
        },
        tf: function(key, args) {
          var text = "" + this.t(key);
          var list = args === undefined ? [] : (args.length === undefined ? [args] : args);
          for (var i = 0; i < list.length; ++i) text = text.replace("%" + (i + 1), list[i]);
          return text;
        },
        /// Cart-side identifiers (`nav`, `teleop`, `keyboard`) arrive as words
        /// and are translated when the table knows them, as on the desktop.
        sourceName: function(value) {
          var word = String(value);
          var text = table["source_" + word];
          if (text === undefined) text = fallback["source_" + word];
          return text === undefined ? word : text;
        }
      };
    },

    /// Bind a json hub view to a component: every pushed key lands on the
    /// component (`page.set(key, value)`), `send()` goes back over the same
    /// socket, and a pushed `{strings, lang}` pair becomes the `tr` lookup.
    /// The component fills the page window.
    ///
    /// With `prefix` every key of the view lands on the component under that
    /// prefix (`page.diagwin_status`): a page hosting several panels needs one
    /// namespace per panel, and the flat keys of the first one stay as they are.
    /// `tr`/`send` always come from the flat view.
    bridge: function(view, page, prefix) {
      page.send = function(msg) { view.send(msg); };
      // an extra namespace gets its own way back (`page.diagwin_send`)
      if (prefix) page.set(prefix + "_send", function(msg) { view.send(msg); });
      var lastStrings = null;
      var lastLang = null;
      // Only the keys a push actually carries reach the page. A view keeps every
      // key it has ever received, so re-applying the whole namespace on each
      // message re-decodes payloads that did not change — a costmap is a 15 kB
      // buffer and every push of it repaints the map.
      var pushed = Object.create(null);
      var push = function() {
        var head = prefix ? prefix + "_" : "";
        for (var key in view.props) {
          var raw = view.props[key];
          if (pushed[key] === raw) continue;
          pushed[key] = raw;
          var value = inflate(raw);
          page.set(head + key, value);
          // a namespace's `download` is a file the host hands the page
          if (key === "download" && value && value.data) api.saveFile(value.name, value.data);
        }
        // the chrome strings ride the flat view
        var strings = prefix ? page.props.strings : view.props.strings;
        var lang = prefix ? page.props.lang : view.props.lang;
        if (strings !== lastStrings || lang !== lastLang) {
          lastStrings = strings;
          lastLang = lang;
          page.set("tr", api.lookup(strings, lang === undefined ? "ru" : lang));
        }
      };
      view.subs.push(push);
      push();
      if (typeof window !== "undefined" && window.addEventListener) {
        // The page fills the viewport; the *client* size (not the window's) is
        // what a scrollbar leaves over, and it is re-measured once the document
        // has settled — an early pass sees an intermediate height.
        var fit = function() {
          var doc = document.documentElement;
          page.set("width", doc.clientWidth || window.innerWidth);
          page.set("height", doc.clientHeight || window.innerHeight);
        };
        fit();
        window.addEventListener("resize", fit);
        window.addEventListener("load", fit);
        setTimeout(fit, 0);
        setTimeout(fit, 60);
        if (typeof ResizeObserver !== "undefined") new ResizeObserver(fit).observe(document.documentElement);
      }
    },

    /// Connect to a radapter json view hub (a `WebsocketServer` with
    /// `protocol = "json"`): every incoming `{namespace: {key: value, ...}}`
    /// message updates that namespace's view, and `view.send(msg)` goes back
    /// over the same socket — the very object a desktop panel gets as `model`
    /// from the GuiModel.
    connect: function(url) {
      var views = Object.create(null);
      var socket = null;
      var retry = null;

      function view(name) {
        if (!views[name]) {
          var node = new Node("Model", null);
          node.send = function(msg) {
            if (socket && socket.readyState === 1) socket.send(JSON.stringify(deflate(msg)));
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

  /// The Qt Quick enum names the shared sources may use.
  global.Text = { AlignLeft: 1, AlignRight: 2, AlignHCenter: 4, AlignJustify: 8,
                  AlignTop: 32, AlignBottom: 64, AlignVCenter: 128, NoWrap: 0, WordWrap: 1 };
  global.TextInput = { AlignLeft: 1, AlignRight: 2, AlignHCenter: 4, AlignTop: 1, AlignVerticallyCenter: 4 };
  /// FileDialog modes: the runtime renders the dialog as the browser's picker.
  global.FileDialog = { OpenFile: 0, OpenFiles: 1, SaveFile: 2 };

  global.__qc = api;
})(typeof globalThis !== "undefined" ? globalThis : this);
