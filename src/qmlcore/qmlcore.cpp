#include "radapter/qmlcore.hpp"
#include "radapter/logs.hpp"
#include "embed/embedded.hpp"
#define PCRE2_CODE_UNIT_WIDTH 8
#include <pcre2.h>
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <set>
#include <system_error>
#include <vector>

// The compiler/runtime pair follows pureqml/qmlcore's shape (component factories
// over a small runtime, module per .qml file) — see radapter/include/radapter/
// qmlcore.hpp. It is written for our subset only, so the Python toolchain the web
// UI used is not needed.

namespace radapter::qmlcore
{

namespace
{

bool isLetter(char c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')
        || static_cast<unsigned char>(c) >= 0x80;
}

bool isDigit(char c) {
    return c >= '0' && c <= '9';
}

bool isLetterOrNumber(char c) {
    return isLetter(c) || isDigit(c);
}

bool isUpper(char c) {
    return c >= 'A' && c <= 'Z';
}

bool isSpace(char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v';
}

char toLower(char c) {
    return isUpper(c) ? char(c - 'A' + 'a') : c;
}

bool startsWith(std::string const& text, char const* prefix) {
    return text.rfind(prefix, 0) == 0;
}

std::string trim(std::string const& text) {
    std::size_t start = 0;
    std::size_t end = text.size();
    while (start < end && isSpace(text[start])) ++start;
    while (end > start && isSpace(text[end - 1])) --end;
    return text.substr(start, end - start);
}

std::string join(std::vector<std::string> const& parts, char const* sep) {
    std::string out;
    for (std::size_t i = 0; i < parts.size(); ++i) {
        if (i) out += sep;
        out += parts[i];
    }
    return out;
}

std::vector<std::string> split(std::string const& text, char sep) {
    std::vector<std::string> parts;
    std::size_t start = 0;
    while (true) {
        auto end = text.find(sep, start);
        if (end == std::string::npos) {
            parts.push_back(text.substr(start));
            return parts;
        }
        parts.push_back(text.substr(start, end - start));
        start = end + 1;
    }
}

struct RegexFree {
    void operator()(pcre2_code* code) const { pcre2_code_free(code); }
};

struct MatchFree {
    void operator()(pcre2_match_data* data) const { pcre2_match_data_free(data); }
};

/// One compiled pattern: capture group 1 of every global match, and of the
/// match anchored at the start of a subject.
class Pattern {
    std::unique_ptr<pcre2_code, RegexFree> code;
    std::unique_ptr<pcre2_match_data, MatchFree> data;
public:
    explicit Pattern(char const* source) {
        int error = 0;
        PCRE2_SIZE offset = 0;
        code.reset(pcre2_compile(reinterpret_cast<PCRE2_SPTR>(source), PCRE2_ZERO_TERMINATED, 0,
                                 &error, &offset, nullptr));
        if (!code) {
            Raise("qmlcore: bad pattern '{}' (error {} at {})", source, error,
                  static_cast<int>(offset));
        }
        data.reset(pcre2_match_data_create_from_pattern(code.get(), nullptr));
    }

    template<typename Fn>
    void Each(std::string const& subject, Fn&& onMatch) const {
        auto const* bytes = reinterpret_cast<PCRE2_SPTR>(subject.data());
        auto size = static_cast<PCRE2_SIZE>(subject.size());
        PCRE2_SIZE start = 0;
        while (start <= size) {
            auto rc = pcre2_match(code.get(), bytes, size, start, 0, data.get(), nullptr);
            if (rc < 0) return;
            auto const* ovec = pcre2_get_ovector_pointer(data.get());
            if (rc >= 2) {
                onMatch(subject.substr(ovec[2], ovec[3] - ovec[2]));
            }
            start = ovec[1];
            if (ovec[0] == ovec[1]) ++start;
        }
    }

    std::optional<std::string> Match(std::string const& subject) const {
        auto const* bytes = reinterpret_cast<PCRE2_SPTR>(subject.data());
        auto size = static_cast<PCRE2_SIZE>(subject.size());
        if (pcre2_match(code.get(), bytes, size, 0, 0, data.get(), nullptr) < 2) {
            return std::nullopt;
        }
        auto const* ovec = pcre2_get_ovector_pointer(data.get());
        return subject.substr(ovec[2], ovec[3] - ovec[2]);
    }
};

struct Token {
    enum Kind { Ident, Number, String, Punct, End } kind = End;
    std::string text;
    int line = 0;
};

class Lexer {
    std::string const& src;
    std::size_t pos = 0;
    int line = 1;
public:
    explicit Lexer(std::string const& source) : src(source) {}

    Token next() {
        skipSpace();
        if (pos >= src.size()) return {Token::End, {}, line};
        auto c = src[pos];
        if (c == '"' || c == '\'') {
            auto start = pos;
            auto quote = c;
            ++pos;
            while (pos < src.size() && src[pos] != quote) {
                if (src[pos] == '\\') ++pos;
                ++pos;
            }
            if (pos >= src.size()) Raise("unterminated string at line {}", line);
            ++pos;
            return {Token::String, src.substr(start, pos - start), line};
        }
        if (isLetter(c) || c == '_' || c == '$') {
            auto start = pos;
            while (pos < src.size()) {
                auto d = src[pos];
                if (!isLetterOrNumber(d) && d != '_' && d != '$') break;
                ++pos;
            }
            return {Token::Ident, src.substr(start, pos - start), line};
        }
        if (isDigit(c) || (c == '.' && pos + 1 < src.size() && isDigit(src[pos + 1]))) {
            auto start = pos;
            while (pos < src.size() && (isLetterOrNumber(src[pos]) || src[pos] == '.')) ++pos;
            return {Token::Number, src.substr(start, pos - start), line};
        }
        ++pos;
        return {Token::Punct, std::string(1, c), line};
    }

private:
    void skipSpace() {
        while (pos < src.size()) {
            auto c = src[pos];
            if (c == '\n') {
                ++line;
                ++pos;
            } else if (isSpace(c)) {
                ++pos;
            } else if (c == '/' && pos + 1 < src.size() && src[pos + 1] == '/') {
                while (pos < src.size() && src[pos] != '\n') ++pos;
            } else if (c == '/' && pos + 1 < src.size() && src[pos + 1] == '*') {
                pos += 2;
                while (pos + 1 < src.size() && !(src[pos] == '*' && src[pos + 1] == '/')) {
                    if (src[pos] == '\n') ++line;
                    ++pos;
                }
                pos = std::min(pos + 2, src.size());
            } else {
                return;
            }
        }
    }
};

struct Stmt {
    enum Kind { Property, Function, Binding, Handler, Signal, Child, Component } kind = Binding;
    std::string name;
    std::string type;
    std::string expr;
    std::string var;      //!< assigned JS variable of a child element
    std::vector<std::string> params;
    std::vector<Stmt> children;
    int line = 0;
};

struct Element {
    std::string type;
    std::vector<Stmt> body;
};

class Parser {
    Lexer lex;
    Token tok;
    Token lookahead;
    bool hasLookahead = false;
    std::string file;
    int childCounter = 0;
public:
    Parser(std::string const& source, std::string const& name) : lex(source), file(name) {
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
            fail("trailing content after the root element");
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

    [[noreturn]] void fail(std::string const& message) const {
        Raise("{}:{}: {}", file, tok.line, message);
    }

    void expect(std::string const& punct) {
        if (tok.kind != Token::Punct || tok.text != punct) {
            fail(fmt::format("expected '{}', got '{}'", punct, tok.text));
        }
        advance();
    }

    std::string expectIdent(char const* what) {
        if (tok.kind != Token::Ident) {
            fail(fmt::format("expected {}, got '{}'", what, tok.text));
        }
        auto text = tok.text;
        advance();
        return text;
    }

    void parseBody(Element& element, bool topLevel) {
        while (true) {
            if (tok.kind == Token::End) {
                if (!topLevel) fail("unexpected end of file");
                return;
            }
            if (tok.kind == Token::Punct && tok.text == "}") {
                if (topLevel) fail("unexpected '}'");
                advance();
                return;
            }
            if (tok.kind == Token::Punct && tok.text == ";") {
                advance();
                continue;
            }
            if (tok.kind != Token::Ident) {
                fail(fmt::format("expected a statement, got '{}'", tok.text));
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
                stmt.var = "child" + std::to_string(++childCounter);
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
                } else if (startsWith(word, "Keys.on") && word.size() > 7) {
                    stmt.kind = Stmt::Handler;
                    stmt.type = "keys";
                    stmt.name = word.substr(7);
                    stmt.name[0] = toLower(stmt.name[0]);
                } else if (startsWith(word, "on") && word.size() > 2 && isUpper(word[2])
                           && word.find('.') == std::string::npos) {
                    stmt.kind = Stmt::Handler;
                    stmt.name = word.substr(2);
                    stmt.name[0] = toLower(stmt.name[0]);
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
            fail(fmt::format("unexpected '{}'", word));
        }
    }

    std::string captureBlock() {
        if (!(tok.kind == Token::Punct && tok.text == "{")) {
            fail("expected a '{' block");
        }
        return captureBraced();
    }

    std::string captureBlockOrValue() {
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
                stmt.var = "child" + std::to_string(++childCounter);
                Element child{type, {}};
                parseBody(child, false);
                stmt.children = std::move(child.body);
                return;
            }
        }
        stmt.expr = captureBlockOrValue();
    }

    std::string captureValue() {
        std::string out;
        int depth = 0;
        int pendingTernary = 0;
        // a `function(...) { … }` value is a literal whose body closes it: there
        // is no ';' after it, so its final '}' ends the value
        bool functionValue = tok.kind == Token::Ident && tok.text == "function";
        while (true) {
            if (tok.kind == Token::End) fail("unexpected end of file in an expression");
            if (depth == 0 && tok.kind == Token::Punct && tok.text == ";") {
                advance();
                return trim(out);
            }
            // an expression value ends with the element body it lives in: a
            // `function(...) { ... }` value has no ';' after it
            if (depth == 0 && tok.kind == Token::Punct && tok.text == "}") {
                return trim(out);
            }
            // `name:` at the top level of a value is the next property, not a
            // part of this expression: the value was not terminated
            if (depth == 0 && tok.kind == Token::Ident) {
                auto const& next = peek();
                if (next.kind == Token::Punct && next.text == ":" && pendingTernary == 0) {
                    fail(fmt::format("missing ';' after the value ('{}:' follows)", tok.text));
                }
            }
            if (depth == 0 && tok.kind == Token::Punct && tok.text == "?") ++pendingTernary;
            if (depth == 0 && tok.kind == Token::Punct && tok.text == ":" && pendingTernary > 0) --pendingTernary;
            if (tok.kind == Token::Punct && (tok.text == "(" || tok.text == "[" || tok.text == "{")) ++depth;
            if (tok.kind == Token::Punct && (tok.text == ")" || tok.text == "]" || tok.text == "}")) --depth;
            auto const wasClose = tok.kind == Token::Punct && tok.text == "}";
            if (!out.empty() && needsSpace(out.back(), tok)) out += ' ';
            out += tok.text;
            advance();
            if (functionValue && wasClose && depth == 0) return trim(out);
        }
    }

    std::string captureBraced() {
        std::string out = "{";
        advance();
        int depth = 1;
        while (depth > 0) {
            if (tok.kind == Token::End) fail("unterminated '{' block");
            if (tok.kind == Token::Punct && tok.text == "{") ++depth;
            if (tok.kind == Token::Punct && tok.text == "}") --depth;
            if (depth > 0) {
                if (!out.empty() && needsSpace(out.back(), tok)) out += ' ';
                out += tok.text;
            }
            advance();
        }
        out += '}';
        return out;
    }

    static bool needsSpace(char prev, Token const& next) {
        if (next.kind == Token::Punct) return false;
        return isLetterOrNumber(prev) || prev == '_' || prev == '$' || prev == '"' || prev == '\'';
    }
};

struct Scope {
    std::set<std::string> ids;
    std::set<std::string> props;
    /// The component root's own methods: QML resolves an unqualified call to
    /// one of them through the component's scope, JS only through the object.
    std::set<std::string> functions;
};

static std::string idName(std::string const& expr) {
    auto name = trim(expr);
    if (name.size() >= 2 && (name.front() == '"' || name.front() == '\'')) {
        name = name.substr(1, name.size() - 2);
    }
    return name;
}

/// The properties every Item has. A shared source reads them bare (`width`,
/// `height`, `visible`) exactly as it does its own, so they belong to the scope;
/// without them a binding compiles to a bare `width` — a ReferenceError that
/// leaves the item on its default.
static std::set<std::string> const& itemPropertyNames() {
    static std::set<std::string> const names = {
        "x", "y", "z", "width", "height", "opacity", "visible", "enabled", "focus",
        "activeFocus", "rotation", "scale", "clip", "anchors", "children",
        "resources", "states", "implicitWidth", "implicitHeight", "objectName"
    };
    return names;
}

/// The methods the base items carry; QML resolves a bare call in the item.
static std::set<std::string> const& itemMethodNames() {
    static std::set<std::string> const names = { "requestPaint", "forceActiveFocus", "update" };
    return names;
}

/// The properties a MouseArea has: the shared panels read them bare inside the
/// area's own handlers and bindings (`pressedButtons`, `containsMouse`).
static std::set<std::string> const& mouseAreaPropertyNames() {
    static std::set<std::string> const names = {
        "pressed", "pressedButtons", "acceptedButtons", "containsMouse", "hoverEnabled",
        "mouseX", "mouseY", "cursorShape", "propagateComposedEvents", "preventStealing",
        "dragThreshold"
    };
    return names;
}

static void collectScope(std::vector<Stmt> const& body, Scope& scope) {
    // `model` and `index` are the repeater delegate's implicit names (QML gives
    // a delegate both); they are read bare, exactly like a property.
    scope.props.insert("model");
    scope.props.insert("index");
    scope.props.insert(itemPropertyNames().begin(), itemPropertyNames().end());
    scope.props.insert(mouseAreaPropertyNames().begin(), mouseAreaPropertyNames().end());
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
static std::vector<std::string> identifiersOf(std::string const& expr) {
    std::vector<std::string> out;
    std::size_t i = 0;
    char prev = 0;
    while (i < expr.size()) {
        auto c = expr[i];
        if (c == '"' || c == '\'') {
            auto quote = c;
            ++i;
            while (i < expr.size() && expr[i] != quote) {
                if (expr[i] == '\\') ++i;
                ++i;
            }
            ++i;
            prev = quote;
        } else if (isLetter(c) || c == '_' || c == '$') {
            auto start = i;
            while (i < expr.size()) {
                auto d = expr[i];
                if (!isLetterOrNumber(d) && d != '_' && d != '$') break;
                ++i;
            }
            auto isCall = i < expr.size() && expr[i] == '(';
            if (prev != '.' && !isCall) {
                out.push_back(expr.substr(start, i - start));
            }
            prev = expr[i - 1];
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
static std::vector<std::string> depsOf(std::string const& expr, Scope const& scope,
                                       std::string const& selfVar) {
    std::vector<std::string> deps;
    for (auto& name: identifiersOf(expr)) {
        if (name == "parent") {
            deps.push_back("\"@parent\"");
        } else if (name == selfVar || scope.ids.count(name)) {
            deps.push_back(name);
        } else if (scope.props.count(name)) {
            deps.push_back(selfVar);
        }
    }
    std::set<std::string> seen;
    deps.erase(std::remove_if(deps.begin(), deps.end(), [&](std::string const& dep) {
        return !seen.insert(dep).second;
    }), deps.end());
    return deps;
}

/// Names a block declares itself (`var f = ...`, `let x`, `const y`, and the
/// `function f(...)` helpers a method keeps to itself): a call to one of those
/// is a call to the local, never to a method of the component.
static std::set<std::string> localsOf(std::string const& expr) {
    static Pattern const pattern("\\b(?:var|let|const|function)\\s+([A-Za-z_$][A-Za-z0-9_$]*)");
    std::set<std::string> out;
    pattern.Each(expr, [&](std::string const& name) { out.insert(name); });
    // a parameter list binds names too (`function line(points, width, dashed)`),
    // and a bare `width` in that body is the parameter, not the item's property
    static Pattern const params("function\\s*(?:[A-Za-z_$][A-Za-z0-9_$]*)?\\s*\\(([^)]*)\\)");
    static Pattern const name("^\\s*([A-Za-z_$][A-Za-z0-9_$]*)");
    params.Each(expr, [&](std::string const& list) {
        for (auto& part: split(list, ',')) {
            if (part.empty()) continue;
            if (auto match = name.Match(part)) out.insert(*match);
        }
    });
    return out;
}

/// Qualify bare property reads with the enclosing node: a QML expression sees
/// its component's properties unqualified, JS does not. `parent` is the node's
/// parent, as in QML.
static std::string qualify(std::string const& expr, Scope const& scope, std::string const& var,
                           std::set<std::string> const& extraLocals = {}) {
    auto locals = localsOf(expr);
    locals.insert(extraLocals.begin(), extraLocals.end());
    std::string out;
    std::string lastWord;
    char previous = 0;
    std::size_t i = 0;
    while (i < expr.size()) {
        auto c = expr[i];
        if (c == '"' || c == '\'') {
            auto quote = c;
            auto start = i++;
            while (i < expr.size() && expr[i] != quote) {
                if (expr[i] == '\\') ++i;
                ++i;
            }
            ++i;
            out += expr.substr(start, i - start);
            lastWord.clear();
            previous = quote;
            continue;
        }
        if (isLetter(c) || c == '_' || c == '$') {
            auto start = i;
            while (i < expr.size()) {
                auto d = expr[i];
                if (!isLetterOrNumber(d) && d != '_' && d != '$') break;
                ++i;
            }
            auto name = expr.substr(start, i - start);
            auto afterDot = !out.empty() && out.back() == '.';
            auto isCall = i < expr.size() && expr[i] == '(';
            // a local declaration (and a function's name) shadows the component's
            // properties: only a read of a property is qualified
            auto declared = lastWord == "var" || lastWord == "let" || lastWord == "const"
                || lastWord == "function";
            // an object literal key (after '{' or ',') is a name, not a read
            auto next = i;
            while (next < expr.size() && isSpace(expr[next])) ++next;
            auto key = next < expr.size() && expr[next] == ':'
                && (previous == '{' || previous == ',');
            if (declared || key) {
                out += name;
            } else if (!afterDot && isCall && !locals.count(name) && scope.functions.count(name)) {
                // a call to a method of this very component: QML finds it in the
                // component's scope, JS must go through the root node
                out += "root[\"" + name + "\"]";
            } else if (!afterDot && isCall && itemMethodNames().count(name)) {
                // a method of the item itself (`requestPaint` on a Canvas)
                out += var + "[\"" + name + "\"]";
            } else if (!afterDot && !isCall && !locals.count(name) && name == "parent") {
                out += var + ".parent";
            } else if (!afterDot && !isCall && scope.ids.count(name)) {
                out += name;
            } else if (!afterDot && !isCall && !locals.count(name) && scope.props.count(name)) {
                out += var + "[\"" + name + "\"]";
            } else {
                out += name;
            }
            lastWord = name;
            previous = name.back();
            continue;
        }
        out += c;
        if (!isSpace(c)) {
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
static std::string anchorMarker(std::string const& expr, Scope const& scope) {
    static std::vector<std::string> const lines = {
        "top", "bottom", "left", "right", "verticalCenter", "horizontalCenter",
        "fill", "centerIn"
    };
    auto e = trim(expr);
    auto head = e;
    auto line = std::string();
    auto dot = e.rfind('.');
    if (dot != std::string::npos && dot > 0) {
        head = e.substr(0, dot);
        line = e.substr(dot + 1);
        if (std::find(lines.begin(), lines.end(), line) == lines.end()) return {};
    }
    if (head != "parent" && !scope.ids.count(head)) return {};
    return line.empty() ? head : head + "." + line;
}

class Emitter {
public:
    std::string out;
private:
    Scope scope;
    int base;
public:
    Emitter(Scope s, int baseIndent) : scope(std::move(s)), base(baseIndent) {}

    std::string generateDef(std::string const& name, Element const& root) {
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
    static std::string jsString(std::string const& value) {
        std::string out = "\"";
        for (auto c: value) {
            if (c == '\\' || c == '"') out += '\\';
            out += c;
        }
        out += '"';
        return out;
    }

    void add(int indent, std::string const& text) {
        out += std::string(static_cast<std::size_t>(indent * 4), ' ') + text + '\n';
    }

    void emitBody(Element const& root, std::string const& varName) {
        createTree(root, varName, "parent", base);
        for (auto& line: idDeclarations(root, varName)) {
            add(base, line);
        }
        auto names = idNames(root);
        if (!names.empty()) {
            std::vector<std::string> pairs;
            for (auto& name: names) pairs.push_back(jsString(name) + ": " + name);
            add(base, "__qc.ids(" + varName + ", {" + join(pairs, ", ") + "});");
        }
        statements(root, varName, base);
        add(base, "return " + varName + ";");
    }

    /// The ids of a component body, so an anchor can name a sibling.
    std::vector<std::string> idNames(Element const& element) const {
        std::vector<std::string> out;
        for (auto& stmt: element.body) {
            if (stmt.kind == Stmt::Binding && stmt.name == "id") out.push_back(idName(stmt.expr));
            if (stmt.kind == Stmt::Child) {
                Element child{stmt.type, stmt.children};
                auto nested = idNames(child);
                out.insert(out.end(), nested.begin(), nested.end());
            }
        }
        return out;
    }

    /// Phase 1: every node exists before any binding evaluates (ids are
    /// file-scoped in QML and bindings may read them in any order).
    void createTree(Element const& element, std::string const& var, std::string const& parent,
                    int indent) {
        add(indent, "var " + var + " = __qc.el(" + jsString(element.type) + ", " + parent + ");");
        for (auto& stmt: element.body) {
            if (stmt.kind != Stmt::Child) continue;
            Element child{stmt.type, stmt.children};
            createTree(child, stmt.var, var, indent);
        }
    }

    /// Phase 2: id aliases.
    std::vector<std::string> idDeclarations(Element const& element, std::string const& var) const {
        std::vector<std::string> out;
        for (auto& stmt: element.body) {
            if (stmt.kind == Stmt::Binding && stmt.name == "id") {
                out.push_back("var " + idName(stmt.expr) + " = " + var + ";");
            }
            if (stmt.kind == Stmt::Child) {
                Element child{stmt.type, stmt.children};
                auto nested = idDeclarations(child, stmt.var);
                out.insert(out.end(), nested.begin(), nested.end());
            }
        }
        return out;
    }

    /// Phase 3: properties, bindings, functions, handlers, signals and the
    /// component-valued properties (delegates).
    void statements(Element const& element, std::string const& var, int indent) {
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
                nestedScope.ids.insert(scope.ids.begin(), scope.ids.end());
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
                    auto target = trim(stmt.expr);
                    auto dot = target.rfind('.');
                    if (dot == std::string::npos || dot == 0) {
                        Raise("{}: alias '{}' must name an id's property", stmt.name, stmt.expr);
                    }
                    add(indent, "__qc.alias(" + var + ", " + jsString(stmt.name) + ", "
                        + target.substr(0, dot) + ", " + jsString(target.substr(dot + 1)) + ");");
                } else if (stmt.expr.empty()) {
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
                auto params = join(stmt.params, ", ");
                add(indent, var + "[" + jsString(stmt.name) + "] = function("
                    + params + ") {");
                add(indent + 1, blockBody(qualify(stmt.expr, scope, var,
                    std::set<std::string>(stmt.params.begin(), stmt.params.end()))));
                add(indent, "};");
                break;
            }
            case Stmt::Handler: {
                auto params = stmt.params.empty() ? std::string("event")
                                                  : join(stmt.params, ", ");
                std::set<std::string> bound(stmt.params.begin(), stmt.params.end());
                if (stmt.type == "component") {
                    add(indent, "__qc.onCompleted(" + var + ", function() {");
                } else if (stmt.type == "keys") {
                    add(indent, "__qc.keys(" + var + ", " + jsString(stmt.name)
                        + ", function(" + params + ") {");
                } else {
                    add(indent, "__qc.on(" + var + ", " + jsString(stmt.name)
                        + ", function(" + (stmt.params.empty() ? std::string() : params) + ") {");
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

    void addBinding(std::string const& key, std::string const& expr, std::string const& var,
                    int indent) {
        if (startsWith(key, "anchors.")) {
            auto marker = anchorMarker(expr, scope);
            if (!marker.empty()) {
                add(indent, "__qc.prop(" + var + ", " + jsString(key) + ", " + jsString(marker) + ");");
                return;
            }
        }
        auto deps = depsOf(expr, scope, var);
        auto list = "[" + join(deps, ", ") + "]";
        // A `{ … }` expression is a QML block: a body with its own `return`,
        // not a value, so it becomes the function body verbatim
        auto body = trim(expr);
        if (!body.empty() && body.front() == '{' && body.back() == '}') {
            add(indent, "__qc.bind(" + var + ", " + jsString(key) + ", function() "
                + qualify(body, scope, var) + ", " + list + ");");
            return;
        }
        add(indent, "__qc.bind(" + var + ", " + jsString(key)
            + ", function() { return (" + qualify(expr, scope, var) + "); }, "
            + list + ");");
    }

    static std::string blockBody(std::string block) {
        if (!block.empty() && block.front() == '{') block = block.substr(1);
        if (!block.empty() && block.back() == '}') block.pop_back();
        return trim(block);
    }
};

}

string Compile(string const& source, string const& name)
{
    auto file = name.empty() ? std::string("<qml>") : name;
    Parser parser(source, file);
    auto root = parser.parse();
    Scope scope;
    collectScope(root.body, scope);
    collectFunctions(root.body, scope);
    Emitter emitter(std::move(scope), 1);
    return emitter.generateDef(name.empty() ? root.type : name, root);
}

string RuntimeSource()
{
    auto src = radapter::embedded::Find("qmlcore/runtime.js");
    return std::string(src);
}

namespace
{

/// Directories a source imports (`import "../Widget"`); the type imports
/// (`import QtQuick;`) carry no quotes and are the platform's, not ours.
std::vector<std::string> importedDirs(std::string const& source)
{
    static Pattern const pattern(R"RX(import\s+"([^"]+)")RX");
    std::vector<std::string> dirs;
    pattern.Each(source, [&](std::string const& dir) {
        if (std::find(dirs.begin(), dirs.end(), dir) == dirs.end()) dirs.push_back(dir);
    });
    return dirs;
}

class PageCompiler {
    std::vector<std::string> modules;
    std::set<std::string> visited;
public:
    void addFile(std::string const& path, std::string const& entryName = {})
    {
        std::error_code ec;
        auto canonical = fs::canonical(path, ec).string();
        if (ec) Raise("qmlcore: no such page source: {}", path);
        if (visited.count(canonical)) return;
        visited.insert(canonical);
        std::ifstream file(path, std::ios::binary);
        if (!file) {
            Raise("qmlcore: cannot read {}", path);
        }
        std::string source{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
        auto name = entryName.empty() ? fs::path(path).stem().string() : entryName;
        modules.push_back(Compile(source, name));
        for (auto& dir: importedDirs(source)) addDir(dir, fs::path(path).parent_path());
    }

    std::string result() const { return join(modules, "\n"); }

private:
    void addDir(std::string const& relative, fs::path const& base)
    {
        auto const dir = base / relative;
        std::error_code ec;
        if (!fs::is_directory(dir, ec)) {
            Raise("qmlcore: import '{}' (from {}) is not a directory", relative, base.string());
        }
        std::vector<fs::path> files;
        for (auto& entry: fs::directory_iterator(dir)) {
            std::error_code status;
            if (!entry.is_regular_file(status) || status) continue;
            auto const name = entry.path().filename().string();
            if (name.empty() || name.front() == '.') continue;
            if (entry.path().extension() != ".qml") continue;
            files.push_back(entry.path());
        }
        std::sort(files.begin(), files.end(), [](fs::path const& a, fs::path const& b) {
            return a.filename() < b.filename();
        });
        for (auto& file: files) addFile(file.string());
    }
};

}

string CompilePage(string const& path)
{
    PageCompiler compiler;
    compiler.addFile(path);
    return compiler.result();
}

}
