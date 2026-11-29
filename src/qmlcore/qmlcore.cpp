#include "radapter/qmlcore.hpp"
#include "radapter/logs.hpp"
#include <QFile>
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
    enum Kind { Property, Function, Binding, Handler, Signal, Child } kind = Binding;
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
    void advance() { tok = lex.next(); }

    [[noreturn]] void fail(QString const& message) const {
        Raise("{}:{}: {}", file, tok.line, message.toStdString());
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
                if (word.startsWith("on") && word.size() > 2 && word.at(2).isUpper()) {
                    stmt.kind = Stmt::Handler;
                    stmt.name = word.mid(2);
                    stmt.name[0] = stmt.name.at(0).toLower();
                } else {
                    stmt.kind = Stmt::Binding;
                    stmt.name = word;
                }
                stmt.expr = captureBlockOrValue();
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
                    stmt.expr = captureBlockOrValue();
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

    QString captureValue() {
        QString out;
        int depth = 0;
        while (true) {
            if (tok.kind == Token::End) fail(QStringLiteral("unexpected end of file in an expression"));
            if (depth == 0 && tok.kind == Token::Punct && tok.text == ";") {
                advance();
                return out.trimmed();
            }
            if (tok.kind == Token::Punct && (tok.text == "(" || tok.text == "[" || tok.text == "{")) ++depth;
            if (tok.kind == Token::Punct && (tok.text == ")" || tok.text == "]" || tok.text == "}")) --depth;
            if (!out.isEmpty() && needsSpace(out.back(), tok)) out += ' ';
            out += tok.text;
            advance();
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
};

static QString idName(QString const& expr) {
    auto name = expr.trimmed();
    if (name.size() >= 2 && (name.front() == '"' || name.front() == '\'')) {
        name = name.mid(1, name.size() - 2);
    }
    return name;
}

static void collectScope(std::vector<Stmt> const& body, Scope& scope) {
    for (auto& stmt: body) {
        if (stmt.kind == Stmt::Binding && stmt.name == "id") {
            scope.ids.insert(idName(stmt.expr));
        }
        if (stmt.kind == Stmt::Property) scope.props.insert(stmt.name);
        if (stmt.kind == Stmt::Child) collectScope(stmt.children, scope);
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
/// element as the element itself (over-invalidates, never misses).
static QStringList depsOf(QString const& expr, Scope const& scope, QString const& selfVar) {
    QStringList deps;
    for (auto& name: identifiersOf(expr)) {
        if (name == selfVar || scope.ids.contains(name)) {
            deps << name;
        } else if (scope.props.contains(name)) {
            deps << selfVar;
        }
    }
    deps.removeDuplicates();
    return deps;
}

/// Qualify bare property reads with the enclosing node: a QML expression sees
/// its component's properties unqualified, JS does not.
static QString qualify(QString const& expr, Scope const& scope, QString const& var) {
    QString out;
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
            if (!afterDot && !isCall && scope.props.contains(name)) {
                out += var + "[\"" + name + "\"]";
            } else {
                out += name;
            }
            continue;
        }
        out += c;
        ++i;
    }
    return out;
}

class Emitter {
    QString out;
    Scope const& scope;
public:
    explicit Emitter(Scope const& s) : scope(s) {}

    QString generate(QString const& name, Element const& root) {
        out.clear();
        add(0, "__qc.def(" + jsString(name) + ", function(__qc, parent) {");
        createTree(root, "root", "parent");
        for (auto& line: idDeclarations(root, "root")) {
            add(1, line);
        }
        statements(root, "root", 1);
        add(1, "return root;");
        add(0, "});");
        return out;
    }

private:
    static QString jsString(QString value) {
        return "\"" + value.replace('\\', "\\\\").replace('"', "\\\"") + "\"";
    }

    void add(int indent, QString const& text) {
        out += QString(indent * 4, ' ') + text + '\n';
    }

    /// Phase 1: every node exists before any binding evaluates (ids are
    /// file-scoped in QML and bindings may read them in any order).
    void createTree(Element const& element, QString const& var, QString const& parent) {
        add(1, "var " + var + " = __qc.el(" + jsString(element.type) + ", " + parent + ");");
        for (auto& stmt: element.body) {
            if (stmt.kind != Stmt::Child) continue;
            Element child{stmt.type, stmt.children};
            createTree(child, stmt.var, var);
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

    /// Phase 3: properties, bindings, functions, handlers and signals.
    void statements(Element const& element, QString const& var, int indent) {
        for (auto& stmt: element.body) {
            switch (stmt.kind) {
            case Stmt::Child: {
                Element child{stmt.type, stmt.children};
                statements(child, stmt.var, indent);
                break;
            }
            case Stmt::Property:
                if (stmt.expr.isEmpty()) {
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
                add(indent, var + "[" + jsString(stmt.name) + "] = function("
                    + stmt.params.join(", ") + ") {");
                add(indent + 1, blockBody(qualify(stmt.expr, scope, var)));
                add(indent, "};");
                break;
            }
            case Stmt::Handler:
                add(indent, "__qc.on(" + var + ", " + jsString(stmt.name) + ", function() {");
                add(indent + 1, blockBody(qualify(stmt.expr, scope, var)));
                add(indent, "});");
                break;
            case Stmt::Signal:
                add(indent, "__qc.signal(" + var + ", " + jsString(stmt.name) + ");");
                break;
            }
        }
    }

    void addBinding(QString const& key, QString const& expr, QString const& var, int indent) {
        auto deps = depsOf(expr, scope, var);
        add(indent, "__qc.bind(" + var + ", " + jsString(key)
            + ", function() { return (" + qualify(expr, scope, var) + "); }, ["
            + deps.join(", ") + "]);");
    }

    static QString blockBody(QString block) {
        if (block.startsWith('{')) block = block.mid(1);
        if (block.endsWith('}')) block.chop(1);
        return block.trimmed();
    }
};

}

QString Compile(QString const& source, QString const& name)
{
    auto file = name.isEmpty() ? QStringLiteral("<qml>") : name;
    Parser parser(source, file);
    auto root = parser.parse();
    Scope scope;
    collectScope(root.body, scope);
    Emitter emitter(scope);
    return emitter.generate(name.isEmpty() ? root.type : name, root);
}

QString RuntimeSource()
{
    QFile file(":/qmlcore/runtime.js");
    if (!file.open(QIODevice::ReadOnly)) {
        Raise("qmlcore runtime resource is missing (:/qmlcore/runtime.js)");
    }
    return QString::fromUtf8(file.readAll());
}

}
