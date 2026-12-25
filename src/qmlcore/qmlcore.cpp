#include "radapter/qmlcore.hpp"
#include "radapter/logs.hpp"
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QSet>
#include <QStringList>
#include <vector>

// The compiler/runtime pair follows pureqml/qmlcore's shape (component factories
// over a small runtime, module per .qml file) — see radapter/include/radapter/
// qmlcore.hpp. It is written for our subset only, so the Python toolchain the web
// UI used is not needed.

namespace radapter::qmlcore
{

namespace
{

struct Token {
    enum Kind { Ident, Number, String, Punct, End } kind = End;
    QString text;
    int line = 0;
};

class Lexer {
    QString const& src;
    int pos = 0;
    int line = 1;
public:
    explicit Lexer(QString const& source) : src(source) {}

    Token next() {
        skipSpace();
        if (pos >= src.size()) return {Token::End, {}, line};
        auto c = src.at(pos);
        if (c == '"' || c == '\'') {
            auto start = pos;
            auto quote = c;
            ++pos;
            while (pos < src.size() && src.at(pos) != quote) {
                if (src.at(pos) == '\\') ++pos;
                ++pos;
            }
            if (pos >= src.size()) Raise("unterminated string at line {}", line);
            ++pos;
            return {Token::String, src.mid(start, pos - start), line};
        }
        if (c.isLetter() || c == '_' || c == '$') {
            auto start = pos;
            while (pos < src.size()) {
                auto d = src.at(pos);
                if (!d.isLetterOrNumber() && d != '_' && d != '$') break;
                ++pos;
            }
            return {Token::Ident, src.mid(start, pos - start), line};
        }
        if (c.isDigit() || (c == '.' && pos + 1 < src.size() && src.at(pos + 1).isDigit())) {
            auto start = pos;
            while (pos < src.size() && (src.at(pos).isLetterOrNumber() || src.at(pos) == '.')) ++pos;
            return {Token::Number, src.mid(start, pos - start), line};
        }
        ++pos;
        return {Token::Punct, QString(c), line};
    }

private:
    void skipSpace() {
        while (pos < src.size()) {
            auto c = src.at(pos);
            if (c == '\n') {
                ++line;
                ++pos;
            } else if (c.isSpace()) {
                ++pos;
            } else if (c == '/' && pos + 1 < src.size() && src.at(pos + 1) == '/') {
                while (pos < src.size() && src.at(pos) != '\n') ++pos;
            } else if (c == '/' && pos + 1 < src.size() && src.at(pos + 1) == '*') {
                pos += 2;
                while (pos + 1 < src.size() && !(src.at(pos) == '*' && src.at(pos + 1) == '/')) {
                    if (src.at(pos) == '\n') ++line;
                    ++pos;
                }
                pos = qMin(pos + 2, int(src.size()));
            } else {
                return;
            }
        }
    }
};

struct Stmt {
    enum Kind { Property, Function, Binding, Handler, Signal, Child, Component } kind = Binding;
    QString name;
    QString type;
    QString expr;
    QString var;      //!< assigned JS variable of a child element
    QStringList params;
    std::vector<Stmt> children;
    int line = 0;
};

struct Element {
    QString type;
    std::vector<Stmt> body;
};

class Parser {
    Lexer lex;
    Token tok;
    Token lookahead;
    bool hasLookahead = false;
    QString file;
    int childCounter = 0;
public:
    Parser(QString const& source, QString const& name) : lex(source), file(name) {
        tok = lex.next();
    }

    Element parse() {
        while (tok.kind == Token::Ident && tok.text == "import") {
            while (tok.kind != Token::End && !(tok.kind == Token::Punct && tok.text == ";")) {
                advance();
            }
            expect(";");
        }
        auto type = expectIdent("a component type");
        expect("{");
        Element root{type, {}};
        parseBody(root, false);
        if (tok.kind != Token::End) {
            fail(QStringLiteral("trailing content after the root element"));
        }
        return root;
    }

private:
    void advance() {
        if (hasLookahead) {
            tok = lookahead;
            hasLookahead = false;
        } else {
            tok = lex.next();
        }
    }

    /// The token after `tok`, without consuming it.
    Token const& peek() {
        if (!hasLookahead) {
            lookahead = lex.next();
            hasLookahead = true;
        }
        return lookahead;
    }

    [[noreturn]] void fail(QString const& message) const {
        Raise("{}:{}: {}", file.toStdString(), tok.line, message.toStdString());
    }

    void expect(QString const& punct) {
        if (tok.kind != Token::Punct || tok.text != punct) {
            fail(QStringLiteral("expected '%1', got '%2'").arg(punct, tok.text));
        }
        advance();
    }

    QString expectIdent(char const* what) {
        if (tok.kind != Token::Ident) {
            fail(QStringLiteral("expected %1, got '%2'").arg(what, tok.text));
        }
        auto text = tok.text;
        advance();
        return text;
    }

    void parseBody(Element& element, bool topLevel) {
        while (true) {
            if (tok.kind == Token::End) {
                if (!topLevel) fail(QStringLiteral("unexpected end of file"));
                return;
            }
            if (tok.kind == Token::Punct && tok.text == "}") {
                if (topLevel) fail(QStringLiteral("unexpected '}'"));
                advance();
                return;
            }
            if (tok.kind == Token::Punct && tok.text == ";") {
                advance();
                continue;
            }
            if (tok.kind != Token::Ident) {
                fail(QStringLiteral("expected a statement, got '%1'").arg(tok.text));
            }
            auto word = tok.text;
            auto line = tok.line;
            advance();
            if (word == "readonly" || word == "required") {
                word = expectIdent("'property'");
            }
            while (tok.kind == Token::Punct && tok.text == ".") {
                advance();
                word += "." + expectIdent("a property name");
            }
            if (tok.kind == Token::Punct && tok.text == "{") {
                advance();
                Stmt stmt;
                stmt.kind = Stmt::Child;
                stmt.type = word;
                stmt.var = "child" + QString::number(++childCounter);
                stmt.line = line;
                Element child{word, {}};
                parseBody(child, false);
                stmt.children = std::move(child.body);
                element.body.push_back(std::move(stmt));
                continue;
            }
            if (tok.kind == Token::Punct && tok.text == ":") {
                advance();
                Stmt stmt;
                stmt.line = line;
                if (word == "Component.onCompleted" || word == "Component.onDestruction") {
                    stmt.kind = Stmt::Handler;
                    stmt.name = "completed";
                    stmt.type = "component";
                } else if (word.startsWith("Keys.on") && word.size() > 7) {
                    stmt.kind = Stmt::Handler;
                    stmt.type = "keys";
                    stmt.name = word.mid(7);
                    stmt.name[0] = stmt.name.at(0).toLower();
                } else if (word.startsWith("on") && word.size() > 2 && word.at(2).isUpper()
                           && !word.contains('.')) {
                    stmt.kind = Stmt::Handler;
                    stmt.name = word.mid(2);
                    stmt.name[0] = stmt.name.at(0).toLower();
                } else {
                    stmt.kind = Stmt::Binding;
                    stmt.name = word;
                }
                parseValue(stmt);
                element.body.push_back(std::move(stmt));
                continue;
            }
            if (word == "property") {
                Stmt stmt;
                stmt.kind = Stmt::Property;
                stmt.line = line;
                stmt.type = expectIdent("a property type");
                stmt.name = expectIdent("a property name");
                if (tok.kind == Token::Punct && tok.text == ":") {
                    advance();
                    parseValue(stmt);
                } else {
                    expect(";");
                }
                element.body.push_back(std::move(stmt));
                continue;
            }
            if (word == "function") {
                Stmt stmt;
                stmt.kind = Stmt::Function;
                stmt.line = line;
                stmt.name = expectIdent("a function name");
                expect("(");
                while (!(tok.kind == Token::Punct && tok.text == ")")) {
                    stmt.params.push_back(expectIdent("a parameter name"));
                    if (tok.kind == Token::Punct && tok.text == ",") advance();
                }
                expect(")");
                stmt.expr = captureBlock();
                element.body.push_back(std::move(stmt));
                continue;
            }
            if (word == "signal") {
                Stmt stmt;
                stmt.kind = Stmt::Signal;
                stmt.line = line;
                stmt.name = expectIdent("a signal name");
                expect(";");
                element.body.push_back(std::move(stmt));
                continue;
            }
            fail(QStringLiteral("unexpected '%1'").arg(word));
        }
    }

    QString captureBlock() {
        if (!(tok.kind == Token::Punct && tok.text == "{")) {
            fail(QStringLiteral("expected a '{' block"));
        }
        return captureBraced();
    }

    QString captureBlockOrValue() {
        if (tok.kind == Token::Punct && tok.text == "{") {
            return captureBraced();
        }
        return captureValue();
    }

    /// A property value: a brace block, `Type { ... }` (a component-valued
    /// property such as a repeater delegate, compiled into a factory), or a
    /// plain expression.
    void parseValue(Stmt& stmt) {
        // a handler written the native way — `Keys.onPressed: function (event) { … }`
        // — carries its own parameter list; the block is the body
        if (stmt.kind == Stmt::Handler && tok.kind == Token::Ident && tok.text == "function") {
            advance();
            expect("(");
            while (!(tok.kind == Token::Punct && tok.text == ")")) {
                stmt.params.push_back(expectIdent("a parameter name"));
                if (tok.kind == Token::Punct && tok.text == ",") advance();
            }
            expect(")");
            stmt.expr = captureBlock();
            return;
        }
        if (tok.kind == Token::Ident) {
            auto const& next = peek();
            if (next.kind == Token::Punct && next.text == "{") {
                auto type = tok.text;
                advance();
                expect("{");
                stmt.kind = Stmt::Component;
                stmt.type = type;
                stmt.var = "child" + QString::number(++childCounter);
                Element child{type, {}};
                parseBody(child, false);
                stmt.children = std::move(child.body);
                return;
            }
        }
        stmt.expr = captureBlockOrValue();
    }

    QString captureValue() {
        QString out;
        int depth = 0;
        int pendingTernary = 0;
        // a `function(...) { … }` value is a literal whose body closes it: there
        // is no ';' after it, so its final '}' ends the value
        bool functionValue = tok.kind == Token::Ident && tok.text == "function";
        while (true) {
            if (tok.kind == Token::End) fail(QStringLiteral("unexpected end of file in an expression"));
            if (depth == 0 && tok.kind == Token::Punct && tok.text == ";") {
                advance();
                return out.trimmed();
            }
            // an expression value ends with the element body it lives in: a
            // `function(...) { ... }` value has no ';' after it
            if (depth == 0 && tok.kind == Token::Punct && tok.text == "}") {
                return out.trimmed();
            }
            // `name:` at the top level of a value is the next property, not a
            // part of this expression: the value was not terminated
            if (depth == 0 && tok.kind == Token::Ident) {
                auto const& next = peek();
                if (next.kind == Token::Punct && next.text == ":" && pendingTernary == 0) {
                    fail(QStringLiteral("missing ';' after the value ('%1:' follows)").arg(tok.text));
                }
            }
            if (depth == 0 && tok.kind == Token::Punct && tok.text == "?") ++pendingTernary;
            if (depth == 0 && tok.kind == Token::Punct && tok.text == ":" && pendingTernary > 0) --pendingTernary;
            if (tok.kind == Token::Punct && (tok.text == "(" || tok.text == "[" || tok.text == "{")) ++depth;
            if (tok.kind == Token::Punct && (tok.text == ")" || tok.text == "]" || tok.text == "}")) --depth;
            auto const wasClose = tok.kind == Token::Punct && tok.text == "}";
            if (!out.isEmpty() && needsSpace(out.back(), tok)) out += ' ';
            out += tok.text;
            advance();
            if (functionValue && wasClose && depth == 0) return out.trimmed();
        }
    }

    QString captureBraced() {
        QString out = "{";
        advance();
        int depth = 1;
        while (depth > 0) {
            if (tok.kind == Token::End) fail(QStringLiteral("unterminated '{' block"));
            if (tok.kind == Token::Punct && tok.text == "{") ++depth;
            if (tok.kind == Token::Punct && tok.text == "}") --depth;
            if (depth > 0) {
                if (!out.isEmpty() && needsSpace(out.back(), tok)) out += ' ';
                out += tok.text;
            }
            advance();
        }
        out += "}";
        return out;
    }

    static bool needsSpace(QChar const& prev, Token const& next) {
        if (next.kind == Token::Punct) return false;
        return prev.isLetterOrNumber() || prev == '_' || prev == '$' || prev == '"' || prev == '\'';
    }
};

struct Scope {
    QSet<QString> ids;
    QSet<QString> props;
    /// The component root's own methods: QML resolves an unqualified call to
    /// one of them through the component's scope, JS only through the object.
    QSet<QString> functions;
};

static QString idName(QString const& expr) {
    auto name = expr.trimmed();
    if (name.size() >= 2 && (name.front() == '"' || name.front() == '\'')) {
        name = name.mid(1, name.size() - 2);
    }
    return name;
}

/// The properties every Item has. A shared source reads them bare (`width`,
/// `height`, `visible`) exactly as it does its own, so they belong to the scope;
/// without them a binding compiles to a bare `width` — a ReferenceError that
/// leaves the item on its default.
static QSet<QString> const& itemPropertyNames() {
    static QSet<QString> const names = {
        "x", "y", "z", "width", "height", "opacity", "visible", "enabled", "focus",
        "activeFocus", "rotation", "scale", "clip", "anchors", "children",
        "resources", "states", "implicitWidth", "implicitHeight", "objectName"
    };
    return names;
}

/// The methods the base items carry; QML resolves a bare call in the item.
static QSet<QString> const& itemMethodNames() {
    static QSet<QString> const names = { "requestPaint", "forceActiveFocus", "update" };
    return names;
}

/// The properties a MouseArea has: the shared panels read them bare inside the
/// area's own handlers and bindings (`pressedButtons`, `containsMouse`).
static QSet<QString> const& mouseAreaPropertyNames() {
    static QSet<QString> const names = {
        "pressed", "pressedButtons", "acceptedButtons", "containsMouse", "hoverEnabled",
        "mouseX", "mouseY", "cursorShape", "propagateComposedEvents", "preventStealing",
        "dragThreshold"
    };
    return names;
}

static void collectScope(std::vector<Stmt> const& body, Scope& scope) {
    // `model` and `index` are the repeater delegate's implicit names (QML gives
    // a delegate both); they are read bare, exactly like a property.
    scope.props.insert(QStringLiteral("model"));
    scope.props.insert(QStringLiteral("index"));
    scope.props.unite(itemPropertyNames());
    scope.props.unite(mouseAreaPropertyNames());
    for (auto& stmt: body) {
        if (stmt.kind == Stmt::Binding && stmt.name == "id") {
            scope.ids.insert(idName(stmt.expr));
        }
        if (stmt.kind == Stmt::Property) scope.props.insert(stmt.name);
        if (stmt.kind == Stmt::Child) collectScope(stmt.children, scope);
    }
}

/// The component root's own methods (not those of its children, and not the
/// helpers a method declares in its own body): a bare `foo(...)` in the
/// component's scope reaches one of these exactly like `root.foo(...)`.
static void collectFunctions(std::vector<Stmt> const& body, Scope& scope) {
    for (auto& stmt: body) {
        if (stmt.kind == Stmt::Function) scope.functions.insert(stmt.name);
    }
}

/// Identifiers an expression really reads: strings skipped, member accesses
/// (`.name`) and calls (`name(`) are not references to the component itself.
static QStringList identifiersOf(QString const& expr) {
    QStringList out;
    int i = 0;
    QChar prev;
    while (i < expr.size()) {
        auto c = expr.at(i);
        if (c == '"' || c == '\'') {
            auto quote = c;
            ++i;
            while (i < expr.size() && expr.at(i) != quote) {
                if (expr.at(i) == '\\') ++i;
                ++i;
            }
            ++i;
            prev = quote;
        } else if (c.isLetter() || c == '_' || c == '$') {
            auto start = i;
            while (i < expr.size()) {
                auto d = expr.at(i);
                if (!d.isLetterOrNumber() && d != '_' && d != '$') break;
                ++i;
            }
            auto isCall = i < expr.size() && expr.at(i) == '(';
            if (prev != '.' && !isCall) {
                out << expr.mid(start, i - start);
            }
            prev = expr.at(i - 1);
        } else {
            prev = c;
            ++i;
        }
    }
    return out;
}

/// The nodes an expression reads: ids by name, properties of the enclosing
/// element as the element itself (over-invalidates, never misses), and `parent`
/// as the runtime marker the binding resolves to the real parent node.
static QStringList depsOf(QString const& expr, Scope const& scope, QString const& selfVar) {
    QStringList deps;
    for (auto& name: identifiersOf(expr)) {
        if (name == "parent") {
            deps << QStringLiteral("\"@parent\"");
        } else if (name == selfVar || scope.ids.contains(name)) {
            deps << name;
        } else if (scope.props.contains(name)) {
            deps << selfVar;
        }
    }
    deps.removeDuplicates();
    return deps;
}

/// Names a block declares itself (`var f = ...`, `let x`, `const y`, and the
/// `function f(...)` helpers a method keeps to itself): a call to one of those
/// is a call to the local, never to a method of the component.
static QSet<QString> localsOf(QString const& expr) {
    static QRegularExpression const pattern(
        QStringLiteral("\\b(?:var|let|const|function)\\s+([A-Za-z_$][A-Za-z0-9_$]*)"));
    QSet<QString> out;
    auto it = pattern.globalMatch(expr);
    while (it.hasNext()) out.insert(it.next().captured(1));
    // a parameter list binds names too (`function line(points, width, dashed)`),
    // and a bare `width` in that body is the parameter, not the item's property
    static QRegularExpression const params(
        QStringLiteral("function\\s*(?:[A-Za-z_$][A-Za-z0-9_$]*)?\\s*\\(([^)]*)\\)"));
    static QRegularExpression const name(QStringLiteral("^\\s*([A-Za-z_$][A-Za-z0-9_$]*)"));
    auto it2 = params.globalMatch(expr);
    while (it2.hasNext()) {
        for (auto& part: it2.next().captured(1).split(',', Qt::SkipEmptyParts)) {
            auto m = name.match(part);
            if (m.hasMatch()) out.insert(m.captured(1));
        }
    }
    return out;
}

/// Qualify bare property reads with the enclosing node: a QML expression sees
/// its component's properties unqualified, JS does not. `parent` is the node's
/// parent, as in QML.
static QString qualify(QString const& expr, Scope const& scope, QString const& var,
                       QSet<QString> const& extraLocals = {}) {
    auto locals = localsOf(expr);
    locals.unite(extraLocals);
    QString out;
    QString lastWord;
    QChar previous;
    int i = 0;
    while (i < expr.size()) {
        auto c = expr.at(i);
        if (c == '"' || c == '\'') {
            auto quote = c;
            auto start = i++;
            while (i < expr.size() && expr.at(i) != quote) {
                if (expr.at(i) == '\\') ++i;
                ++i;
            }
            ++i;
            out += expr.mid(start, i - start);
            lastWord.clear();
            previous = quote;
            continue;
        }
        if (c.isLetter() || c == '_' || c == '$') {
            auto start = i;
            while (i < expr.size()) {
                auto d = expr.at(i);
                if (!d.isLetterOrNumber() && d != '_' && d != '$') break;
                ++i;
            }
            auto name = expr.mid(start, i - start);
            auto afterDot = !out.isEmpty() && out.endsWith('.');
            auto isCall = i < expr.size() && expr.at(i) == '(';
            // a local declaration (and a function's name) shadows the component's
            // properties: only a read of a property is qualified
            auto declared = lastWord == "var" || lastWord == "let" || lastWord == "const"
                || lastWord == "function";
            // an object literal key (after '{' or ',') is a name, not a read
            auto next = i;
            while (next < expr.size() && expr.at(next).isSpace()) ++next;
            auto key = next < expr.size() && expr.at(next) == ':'
                && (previous == '{' || previous == ',');
            if (declared || key) {
                out += name;
            } else if (!afterDot && isCall && !locals.contains(name) && scope.functions.contains(name)) {
                // a call to a method of this very component: QML finds it in the
                // component's scope, JS must go through the root node
                out += "root[\"" + name + "\"]";
            } else if (!afterDot && isCall && itemMethodNames().contains(name)) {
                // a method of the item itself (`requestPaint` on a Canvas)
                out += var + "[\"" + name + "\"]";
            } else if (!afterDot && !isCall && !locals.contains(name) && name == "parent") {
                out += var + ".parent";
            } else if (!afterDot && !isCall && scope.ids.contains(name)) {
                out += name;
            } else if (!afterDot && !isCall && !locals.contains(name) && scope.props.contains(name)) {
                out += var + "[\"" + name + "\"]";
            } else {
                out += name;
            }
            lastWord = name;
            previous = name.back();
            continue;
        }
        out += c;
        if (!c.isSpace()) {
            lastWord.clear();
            previous = c;
        }
        ++i;
    }
    return out;
}

/// An anchor naming an item (`parent`, `parent.bottom`, `speedChart.top`) is a
/// marker string; the runtime resolves it against the component's id table when
/// it lays the tree out. Numeric anchors stay bindings.
static QString anchorMarker(QString const& expr, Scope const& scope) {
    static QStringList const lines = {
        "top", "bottom", "left", "right", "verticalCenter", "horizontalCenter",
        "fill", "centerIn"
    };
    auto e = expr.trimmed();
    auto head = e;
    auto line = QString();
    auto dot = e.lastIndexOf('.');
    if (dot > 0) {
        head = e.left(dot);
        line = e.mid(dot + 1);
        if (!lines.contains(line)) return {};
    }
    if (head != "parent" && !scope.ids.contains(head)) return {};
    return line.isEmpty() ? head : head + "." + line;
}

class Emitter {
public:
    QString out;
private:
    Scope scope;
    int base;
public:
    Emitter(Scope s, int baseIndent) : scope(std::move(s)), base(baseIndent) {}

    QString generateDef(QString const& name, Element const& root) {
        out.clear();
        out += "__qc.def(" + jsString(name) + ", function(__qc, parent) {\n";
        emitBody(root, "root");
        out += "});\n";
        return out;
    }

    /// A component body (`function(__qc, parent) { ... }` content) with its own
    /// id/property scope: what a repeater delegate is compiled into.
    void emitComponent(Element const& root) {
        emitBody(root, "root");
    }

private:
    static QString jsString(QString value) {
        return "\"" + value.replace('\\', "\\\\").replace('"', "\\\"") + "\"";
    }

    void add(int indent, QString const& text) {
        out += QString(indent * 4, ' ') + text + '\n';
    }

    void emitBody(Element const& root, QString const& varName) {
        createTree(root, varName, "parent", base);
        for (auto& line: idDeclarations(root, varName)) {
            add(base, line);
        }
        auto names = idNames(root);
        if (!names.isEmpty()) {
            QStringList pairs;
            for (auto& name: names) pairs << jsString(name) + ": " + name;
            add(base, "__qc.ids(" + varName + ", {" + pairs.join(", ") + "});");
        }
        statements(root, varName, base);
        add(base, "return " + varName + ";");
    }

    /// The ids of a component body, so an anchor can name a sibling.
    QStringList idNames(Element const& element) const {
        QStringList out;
        for (auto& stmt: element.body) {
            if (stmt.kind == Stmt::Binding && stmt.name == "id") out << idName(stmt.expr);
            if (stmt.kind == Stmt::Child) {
                Element child{stmt.type, stmt.children};
                out += idNames(child);
            }
        }
        return out;
    }

    /// Phase 1: every node exists before any binding evaluates (ids are
    /// file-scoped in QML and bindings may read them in any order).
    void createTree(Element const& element, QString const& var, QString const& parent, int indent) {
        add(indent, "var " + var + " = __qc.el(" + jsString(element.type) + ", " + parent + ");");
        for (auto& stmt: element.body) {
            if (stmt.kind != Stmt::Child) continue;
            Element child{stmt.type, stmt.children};
            createTree(child, stmt.var, var, indent);
        }
    }

    /// Phase 2: id aliases.
    QStringList idDeclarations(Element const& element, QString const& var) const {
        QStringList out;
        for (auto& stmt: element.body) {
            if (stmt.kind == Stmt::Binding && stmt.name == "id") {
                out << "var " + idName(stmt.expr) + " = " + var + ";";
            }
            if (stmt.kind == Stmt::Child) {
                Element child{stmt.type, stmt.children};
                out += idDeclarations(child, stmt.var);
            }
        }
        return out;
    }

    /// Phase 3: properties, bindings, functions, handlers, signals and the
    /// component-valued properties (delegates).
    void statements(Element const& element, QString const& var, int indent) {
        for (auto& stmt: element.body) {
            switch (stmt.kind) {
            case Stmt::Child: {
                Element child{stmt.type, stmt.children};
                statements(child, stmt.var, indent);
                break;
            }
            case Stmt::Component: {
                Element child{stmt.type, stmt.children};
                Scope nestedScope;
                collectScope(child.body, nestedScope);
                collectFunctions(child.body, nestedScope);
                // a delegate also sees the ids of the component that declares it
                // (they are closure variables of the enclosing factory)
                nestedScope.ids.unite(scope.ids);
                Emitter nested(std::move(nestedScope), indent + 2);
                nested.emitComponent(child);
                add(indent, "__qc.prop(" + var + ", " + jsString(stmt.name)
                    + ", __qc.comp(function(__qc, parent) {");
                out += nested.out;
                add(indent, "}));");
                break;
            }
            case Stmt::Property:
                if (stmt.type == "alias") {
                    auto target = stmt.expr.trimmed();
                    auto dot = target.lastIndexOf('.');
                    if (dot <= 0) {
                        Raise("{}: alias '{}' must name an id's property", stmt.name.toStdString(),
                              stmt.expr.toStdString());
                    }
                    add(indent, "__qc.alias(" + var + ", " + jsString(stmt.name) + ", "
                        + target.left(dot) + ", " + jsString(target.mid(dot + 1)) + ");");
                } else if (stmt.expr.isEmpty()) {
                    add(indent, "__qc.prop(" + var + ", " + jsString(stmt.name) + ", undefined);");
                } else {
                    addBinding(stmt.name, stmt.expr, var, indent);
                }
                break;
            case Stmt::Binding:
                if (stmt.name == "id") break;
                addBinding(stmt.name, stmt.expr, var, indent);
                break;
            case Stmt::Function: {
                // the parameters are locals of the body: `qualify` must not take
                // one of them for a property of the item
                auto params = stmt.params.join(", ");
                add(indent, var + "[" + jsString(stmt.name) + "] = function("
                    + params + ") {");
                add(indent + 1, blockBody(qualify(stmt.expr, scope, var,
                    QSet<QString>(stmt.params.begin(), stmt.params.end()))));
                add(indent, "};");
                break;
            }
            case Stmt::Handler: {
                auto params = stmt.params.isEmpty() ? QStringLiteral("event")
                                                    : stmt.params.join(", ");
                QSet<QString> bound(stmt.params.begin(), stmt.params.end());
                if (stmt.type == "component") {
                    add(indent, "__qc.onCompleted(" + var + ", function() {");
                } else if (stmt.type == "keys") {
                    add(indent, "__qc.keys(" + var + ", " + jsString(stmt.name)
                        + ", function(" + params + ") {");
                } else {
                    add(indent, "__qc.on(" + var + ", " + jsString(stmt.name)
                        + ", function(" + (stmt.params.isEmpty() ? QString() : params) + ") {");
                }
                add(indent + 1, blockBody(qualify(stmt.expr, scope, var, bound)));
                add(indent, "});");
                break;
            }
            case Stmt::Signal:
                add(indent, "__qc.signal(" + var + ", " + jsString(stmt.name) + ");");
                break;
            }
        }
    }

    void addBinding(QString const& key, QString const& expr, QString const& var, int indent) {
        if (key.startsWith("anchors.")) {
            auto marker = anchorMarker(expr, scope);
            if (!marker.isEmpty()) {
                add(indent, "__qc.prop(" + var + ", " + jsString(key) + ", " + jsString(marker) + ");");
                return;
            }
        }
        auto deps = depsOf(expr, scope, var);
        auto list = QStringLiteral("[") + deps.join(", ") + QStringLiteral("]");
        // A `{ … }` expression is a QML block: a body with its own `return`,
        // not a value, so it becomes the function body verbatim
        auto body = expr.trimmed();
        if (body.startsWith('{') && body.endsWith('}')) {
            add(indent, "__qc.bind(" + var + ", " + jsString(key) + ", function() "
                + qualify(body, scope, var) + ", " + list + ");");
            return;
        }
        add(indent, "__qc.bind(" + var + ", " + jsString(key)
            + ", function() { return (" + qualify(expr, scope, var) + "); }, "
            + list + ");");
    }

    static QString blockBody(QString block) {
        if (block.startsWith('{')) block = block.mid(1);
        if (block.endsWith('}')) block.chop(1);
        return block.trimmed();
    }
};

}

static QString compileImpl(QString const& source, QString const& name)
{
    auto file = name.isEmpty() ? QStringLiteral("<qml>") : name;
    Parser parser(source, file);
    auto root = parser.parse();
    Scope scope;
    collectScope(root.body, scope);
    collectFunctions(root.body, scope);
    Emitter emitter(std::move(scope), 1);
    return emitter.generateDef(name.isEmpty() ? root.type : name, root);
}

static QString runtimeSourceImpl()
{
    QFile file(":/qmlcore/runtime.js");
    if (!file.open(QIODevice::ReadOnly)) {
        Raise("qmlcore runtime resource is missing (:/qmlcore/runtime.js)");
    }
    return QString::fromUtf8(file.readAll());
}

namespace
{

/// Directories a source imports (`import "../Widget"`); the type imports
/// (`import QtQuick;`) carry no quotes and are the platform's, not ours.
QStringList importedDirs(QString const& source)
{
    static QRegularExpression const pattern(R"RX(import\s+"([^"]+)")RX");
    QStringList dirs;
    auto it = pattern.globalMatch(source);
    while (it.hasNext()) {
        auto match = it.next();
        auto dir = match.captured(1);
        if (!dirs.contains(dir)) dirs << dir;
    }
    return dirs;
}

class PageCompiler {
    QStringList modules;
    QSet<QString> visited;
public:
    void addFile(QString const& path, QString const& entryName = {})
    {
        QFileInfo info(path);
        auto canonical = info.canonicalFilePath();
        if (canonical.isEmpty()) Raise("qmlcore: no such page source: {}", path.toStdString());
        if (visited.contains(canonical)) return;
        visited.insert(canonical);
        QFile file(path);
        if (!file.open(QIODevice::ReadOnly)) {
            Raise("qmlcore: cannot read {}", path.toStdString());
        }
        auto source = QString::fromUtf8(file.readAll());
        modules << compileImpl(source, entryName.isEmpty() ? info.baseName() : entryName);
        for (auto& dir: importedDirs(source)) addDir(dir, info.dir());
    }

    QString result() const { return modules.join('\n'); }

private:
    void addDir(QString const& relative, QDir const& base)
    {
        QDir dir(base.filePath(relative));
        if (!dir.exists()) {
            Raise("qmlcore: import '{}' (from {}) is not a directory", relative.toStdString(),
                  base.path().toStdString());
        }
        auto entries = dir.entryInfoList({"*.qml"}, QDir::Files, QDir::Name);
        for (auto& entry: entries) addFile(entry.filePath());
    }
};

}

static QString compilePageImpl(QString const& path)
{
    PageCompiler compiler;
    auto info = QFileInfo(path);
    compiler.addFile(path, info.baseName());
    return compiler.result();
}

string Compile(string const& source, string const& name)
{
    return compileImpl(QString::fromStdString(source), QString::fromStdString(name)).toStdString();
}

string RuntimeSource()
{
    return runtimeSourceImpl().toStdString();
}

string CompilePage(string const& path)
{
    return compilePageImpl(QString::fromStdString(path)).toStdString();
}

}
