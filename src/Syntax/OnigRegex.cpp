#include "Syntax/OnigRegex.h"
#include <algorithm>
#include <bitset>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <functional>
#include <map>
#include <tuple>
#include <type_traits>

struct ClassSet {
    std::vector<std::pair<uint32_t, uint32_t>> ranges;
    std::vector<std::string> named;  // posix / property names, optionally prefixed with ^ to negate
    std::vector<ClassSet> nested;
    std::vector<ClassSet> intersect;  // for [a&&b]: every operand must match
    bool negate = false;
};

struct OnigRegex::Node {
    enum Kind { Char, Str, Any, Class, Seq, Alt, Group, NonCap, Repeat, Look, Atomic, Anchor, Backref, Empty } kind = Empty;
    uint32_t ch = 0;
    bool icase = false;
    ClassSet set;
    std::vector<int> kids;
    int index = 0;                 // group number, backref number, anchor kind
    int min = 0, max = -1, mode = 0;  // repeat: mode 0 greedy, 1 lazy; lookbehind: the bytes its body can span
    bool behind = false, negative = false;  // lookaround
    std::string str;               // Str: a run of ASCII characters
    std::bitset<128> ascii;        // Class: the ASCII characters it matches
    std::vector<std::bitset<256>> starts;  // Alt: the bytes each branch can start with
};

OnigRegex::~OnigRegex() = default;

namespace {

using Node = OnigRegex::Node;

enum AnchorKind { BOL, EOL, BOS, EOS, EOSNL, WORDB, NWORDB, ANCHOR_G };

bool isWordByte(unsigned char c) { return std::isalnum(c) || c == '_' || c >= 128; }

// Decodes one UTF-8 character at pos; returns its length (at least 1).
size_t decodeUtf8(const std::string& s, size_t pos, uint32_t& cp) {
    unsigned char c = static_cast<unsigned char>(s[pos]);
    if (c < 0x80) { cp = c; return 1; }
    size_t len = c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : c >= 0xC0 ? 2 : 1;
    if (len == 1 || pos + len > s.size()) { cp = c; return 1; }
    cp = c & (0xFF >> (len + 1));
    for (size_t i = 1; i < len; ++i) cp = (cp << 6) | (static_cast<unsigned char>(s[pos + i]) & 0x3F);
    return len;
}

bool namedClassHas(const std::string& rawName, uint32_t cp) {
    std::string name = rawName;
    bool neg = false;
    if (!name.empty() && name[0] == '^') { neg = true; name.erase(0, 1); }
    for (auto& c : name) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    bool ascii = cp < 128;
    int c = static_cast<int>(cp);
    bool r = false;
    if (name == "alpha" || name == "l" || name == "letter") r = ascii ? std::isalpha(c) != 0 : true;
    else if (name == "digit" || name == "d" || name == "n" || name == "nd") r = ascii && std::isdigit(c);
    else if (name == "alnum") r = ascii ? std::isalnum(c) != 0 : true;
    else if (name == "upper" || name == "lu") r = ascii && std::isupper(c);
    else if (name == "lower" || name == "ll") r = ascii && std::islower(c);
    else if (name == "space" || name == "s") r = ascii && std::isspace(c);
    else if (name == "blank") r = cp == ' ' || cp == '\t';
    else if (name == "punct" || name == "p") r = ascii && std::ispunct(c);
    else if (name == "word" || name == "w") r = ascii ? (std::isalnum(c) || c == '_') : true;
    else if (name == "xdigit" || name == "h") r = ascii && std::isxdigit(c);
    else if (name == "cntrl") r = ascii && std::iscntrl(c);
    else if (name == "graph") r = ascii ? (std::isgraph(c) != 0) : true;
    else if (name == "print") r = ascii ? (std::isprint(c) != 0) : true;
    else if (name == "ascii") r = ascii;
    return neg ? !r : r;
}

bool classMatches(const ClassSet& set, uint32_t cp, bool icase) {
    if (!set.intersect.empty()) {
        bool all = true;
        for (auto& operand : set.intersect) if (!classMatches(operand, cp, icase)) { all = false; break; }
        return set.negate ? !all : all;
    }
    bool hit = false;
    for (auto& [lo, hi] : set.ranges) {
        if (cp >= lo && cp <= hi) { hit = true; break; }
        if (icase && cp < 128) {
            uint32_t other = std::islower(static_cast<int>(cp)) ? static_cast<uint32_t>(std::toupper(static_cast<int>(cp))) : static_cast<uint32_t>(std::tolower(static_cast<int>(cp)));
            if (other >= lo && other <= hi) { hit = true; break; }
        }
    }
    if (!hit) for (auto& name : set.named) if (namedClassHas(name, cp)) { hit = true; break; }
    if (!hit) for (auto& inner : set.nested) if (classMatches(inner, cp, icase)) { hit = true; break; }
    return set.negate ? !hit : hit;
}

// Every ASCII character a class matches, worked out once when the pattern compiles.
std::bitset<128> classAscii(const ClassSet& set, bool icase) {
    std::bitset<128> bits;
    if (!set.intersect.empty()) {
        bits.set();
        for (auto& operand : set.intersect) bits &= classAscii(operand, icase);
        return set.negate ? ~bits : bits;
    }
    for (auto& [lo, hi] : set.ranges) for (uint32_t c = lo; c <= hi && c < 128; ++c) {
        bits.set(c);
        if (icase) { bits.set(static_cast<size_t>(std::tolower(static_cast<int>(c)))); bits.set(static_cast<size_t>(std::toupper(static_cast<int>(c)))); }
    }
    static thread_local std::map<std::string, std::bitset<128>> known;
    for (auto& name : set.named) {
        auto it = known.find(name);
        if (it == known.end()) {
            std::bitset<128> named;
            for (uint32_t c = 0; c < 128; ++c) named[c] = namedClassHas(name, c);
            it = known.emplace(name, named).first;
        }
        bits |= it->second;
    }
    for (auto& inner : set.nested) bits |= classAscii(inner, icase);
    return set.negate ? ~bits : bits;
}

}  // namespace

struct Compiler {
    const std::string& pat;
    size_t i = 0;
    OnigRegex& re;
    std::string error;
    bool icase = false, extended = false;
    std::map<std::string, int> names;

    Compiler(const std::string& p, OnigRegex& r) : pat(p), re(r) {}

    int add(Node n) {
        re.nodes_.push_back(std::make_unique<Node>(std::move(n)));
        return static_cast<int>(re.nodes_.size()) - 1;
    }
    bool more() const { return i < pat.size(); }
    void fail(const std::string& why) { if (error.empty()) error = why; }

    int parseAlt() {
        std::vector<int> branches;
        branches.push_back(parseSeq());
        while (more() && pat[i] == '|') { ++i; branches.push_back(parseSeq()); }
        if (branches.size() == 1) return branches[0];
        Node n; n.kind = Node::Alt; n.kids = branches;
        return add(std::move(n));
    }

    void skipExtended() {
        while (extended && more()) {
            if (std::isspace(static_cast<unsigned char>(pat[i]))) { ++i; continue; }
            if (pat[i] == '#') { while (more() && pat[i] != '\n') ++i; continue; }
            break;
        }
    }

    int parseSeq() {
        std::vector<int> items;
        while (true) {
            skipExtended();
            if (!more() || pat[i] == '|' || pat[i] == ')') break;
            int atom = parseAtom();
            if (!error.empty()) return 0;
            if (atom < 0) continue;  // flag-only group
            atom = parseQuantifiers(atom);
            Node& next = *re.nodes_[static_cast<size_t>(atom)];
            if (next.kind == Node::Char && next.ch < 128) {   // characters in a row are compared as one string
                next.kind = Node::Str;
                next.str.assign(1, static_cast<char>(next.icase ? std::tolower(static_cast<int>(next.ch)) : static_cast<int>(next.ch)));
                Node* last = items.empty() ? nullptr : re.nodes_[static_cast<size_t>(items.back())].get();
                if (last && last->kind == Node::Str && last->icase == next.icase) { last->str += next.str; continue; }
            }
            items.push_back(atom);
        }
        if (items.size() == 1) return items[0];
        Node n; n.kind = Node::Seq; n.kids = items;
        return add(std::move(n));
    }

    int parseQuantifiers(int atom) {
        while (true) {
            skipExtended();
            if (!more()) return atom;
            int mn = 0, mx = -1;
            char c = pat[i];
            if (c == '*') { mn = 0; mx = -1; ++i; }
            else if (c == '+') { mn = 1; mx = -1; ++i; }
            else if (c == '?') { mn = 0; mx = 1; ++i; }
            else if (c == '{') {
                size_t j = i + 1;
                std::string a, b;
                bool comma = false;
                while (j < pat.size() && (std::isdigit(static_cast<unsigned char>(pat[j])) || pat[j] == ',')) {
                    if (pat[j] == ',') comma = true; else (comma ? b : a) += pat[j];
                    ++j;
                }
                if (j >= pat.size() || pat[j] != '}' || (a.empty() && b.empty())) return atom;  // a literal brace
                mn = a.empty() ? 0 : std::stoi(a);
                mx = comma ? (b.empty() ? -1 : std::stoi(b)) : mn;
                i = j + 1;
            } else return atom;
            int mode = 0;
            if (more() && pat[i] == '?') { mode = 1; ++i; }
            else if (more() && pat[i] == '+' && c != '{') { mode = 2; ++i; }
            Node rep; rep.kind = Node::Repeat; rep.kids = {atom}; rep.min = mn; rep.max = mx; rep.mode = mode == 1 ? 1 : 0;
            int node = add(std::move(rep));
            if (mode == 2) { Node at; at.kind = Node::Atomic; at.kids = {node}; node = add(std::move(at)); }
            atom = node;
        }
    }

    int charNode(uint32_t cp) { Node n; n.kind = Node::Char; n.ch = cp; n.icase = icase; return add(std::move(n)); }
    int classNode(ClassSet s) { Node n; n.kind = Node::Class; n.set = std::move(s); n.icase = icase; n.ascii = classAscii(n.set, icase); return add(std::move(n)); }
    int anchorNode(int kind) { Node n; n.kind = Node::Anchor; n.index = kind; return add(std::move(n)); }

    uint32_t readCodepoint() {
        uint32_t cp = 0;
        size_t len = decodeUtf8(pat, i, cp);
        i += len;
        return cp;
    }

    bool escapeClass(char e, ClassSet& out) {
        switch (e) {
            case 'd': out.named.push_back("digit"); return true;
            case 'D': out.named.push_back("^digit"); return true;
            case 'w': out.named.push_back("word"); return true;
            case 'W': out.named.push_back("^word"); return true;
            case 's': out.named.push_back("space"); return true;
            case 'S': out.named.push_back("^space"); return true;
            case 'h': out.named.push_back("xdigit"); return true;
            case 'H': out.named.push_back("^xdigit"); return true;
            default: return false;
        }
    }

    // After a backslash inside or outside a class: a single literal code point for simple escapes.
    uint32_t escapedChar(char e) {
        switch (e) {
            case 'n': return '\n';
            case 't': return '\t';
            case 'r': return '\r';
            case 'f': return '\f';
            case 'v': return '\v';
            case 'a': return 7;
            case 'e': return 27;
            case 'x': case 'u': {
                int digits = e == 'u' ? 4 : 2;
                bool braces = more() && pat[i] == '{';
                if (braces) ++i;
                uint32_t v = 0;
                int n = 0;
                while (more() && std::isxdigit(static_cast<unsigned char>(pat[i])) && (braces || n < digits)) { v = v * 16 + static_cast<uint32_t>(std::stoi(std::string(1, pat[i]), nullptr, 16)); ++i; ++n; }
                if (braces && more() && pat[i] == '}') ++i;
                return v;
            }
            default: return static_cast<unsigned char>(e);
        }
    }

    void parsePropertyName(std::string& name, bool& negate) {
        // after \p or \P: {Name} or {^Name}
        negate = false;
        if (more() && pat[i] == '{') {
            ++i;
            if (more() && pat[i] == '^') { negate = true; ++i; }
            while (more() && pat[i] != '}') name += pat[i++];
            if (more()) ++i;
        }
    }

    ClassSet parseClass() {  // after '['
        ClassSet set;
        std::vector<ClassSet> operands;  // the finished parts of a && chain
        bool wholeNegate = false;
        auto closeClass = [&]() {
            if (operands.empty()) { set.negate = wholeNegate; return set; }
            operands.push_back(std::move(set));
            ClassSet joined;
            joined.negate = wholeNegate;
            joined.intersect = std::move(operands);
            return joined;
        };
        if (more() && pat[i] == '^') { wholeNegate = true; ++i; }
        bool first = true;
        while (more()) {
            char c = pat[i];
            if (c == ']' && !first) { ++i; return closeClass(); }
            first = false;
            if (c == '[') {
                if (i + 1 < pat.size() && pat[i + 1] == ':') {
                    size_t end = pat.find(":]", i + 2);
                    if (end != std::string::npos) {
                        std::string name = pat.substr(i + 2, end - i - 2);
                        set.named.push_back(name);
                        i = end + 2;
                        continue;
                    }
                }
                ++i;
                set.nested.push_back(parseClass());
                continue;
            }
            if (c == '&' && i + 1 < pat.size() && pat[i + 1] == '&') {
                i += 2;
                operands.push_back(std::move(set));
                set = ClassSet();
                continue;
            }
            uint32_t lo;
            if (c == '\\' && i + 1 < pat.size()) {
                char e = pat[i + 1];
                i += 2;
                if (escapeClass(e, set)) continue;
                if (e == 'p' || e == 'P') { std::string name; bool neg; parsePropertyName(name, neg); set.named.push_back((neg != (e == 'P') ? "^" : "") + name); continue; }
                lo = escapedChar(e);
            } else lo = readCodepoint();
            uint32_t hi = lo;
            if (i + 1 < pat.size() && pat[i] == '-' && pat[i + 1] != ']') {
                ++i;
                if (pat[i] == '\\' && i + 1 < pat.size()) { char e = pat[i + 1]; i += 2; hi = escapedChar(e); }
                else hi = readCodepoint();
            }
            set.ranges.emplace_back(lo, hi);
        }
        fail("unterminated character class");
        return closeClass();
    }

    int parseAtom() {
        char c = pat[i];
        if (c == '(') return parseGroup();
        if (c == '[') { ++i; return classNode(parseClass()); }
        if (c == '.') { ++i; Node n; n.kind = Node::Any; return add(std::move(n)); }
        if (c == '^') { ++i; return anchorNode(BOL); }
        if (c == '$') { ++i; return anchorNode(EOL); }
        if (c == '\\') {
            if (i + 1 >= pat.size()) { fail("trailing backslash"); return 0; }
            char e = pat[i + 1];
            i += 2;
            ClassSet cs;
            if (escapeClass(e, cs)) return classNode(cs);
            switch (e) {
                case 'b': return anchorNode(WORDB);
                case 'B': return anchorNode(NWORDB);
                case 'A': return anchorNode(BOS);
                case 'z': return anchorNode(EOS);
                case 'Z': return anchorNode(EOSNL);
                case 'G': return anchorNode(ANCHOR_G);
                case 'R': { ClassSet nl; nl.ranges.emplace_back('\n', '\r'); return classNode(nl); }
                case 'p': case 'P': { std::string name; bool neg; parsePropertyName(name, neg); ClassSet s; s.named.push_back((neg != (e == 'P') ? "^" : "") + name); return classNode(s); }
                case 'k': {
                    if (more() && (pat[i] == '<' || pat[i] == '\'')) {
                        char close = pat[i] == '<' ? '>' : '\'';
                        ++i;
                        std::string name;
                        while (more() && pat[i] != close) name += pat[i++];
                        if (more()) ++i;
                        Node n; n.kind = Node::Backref; n.icase = icase;
                        if (!name.empty() && std::isdigit(static_cast<unsigned char>(name[0]))) n.index = std::stoi(name);
                        else n.index = names.count(name) ? names[name] : 0;
                        return add(std::move(n));
                    }
                    return charNode('k');
                }
                default:
                    if (e >= '1' && e <= '9') { Node n; n.kind = Node::Backref; n.icase = icase; n.index = e - '0'; return add(std::move(n)); }
                    return charNode(escapedChar(e));
            }
        }
        return charNode(readCodepoint());
    }

    int parseGroup() {  // at '('
        ++i;
        Node n;
        if (more() && pat[i] == '?') {
            ++i;
            if (!more()) { fail("bad group"); return 0; }
            char t = pat[i];
            if (t == ':') { ++i; n.kind = Node::NonCap; }
            else if (t == '>') { ++i; n.kind = Node::Atomic; }
            else if (t == '=' || t == '!') { ++i; n.kind = Node::Look; n.negative = t == '!'; }
            else if (t == '<' && i + 1 < pat.size() && (pat[i + 1] == '=' || pat[i + 1] == '!')) { n.kind = Node::Look; n.behind = true; n.negative = pat[i + 1] == '!'; i += 2; }
            else if (t == '<' || t == '\'' || t == 'P') {
                if (t == 'P') ++i;
                char close = pat[i] == '\'' ? '\'' : '>';
                ++i;
                std::string name;
                while (more() && pat[i] != close) name += pat[i++];
                if (more()) ++i;
                n.kind = Node::Group; n.index = ++re.groupCount_;
                names[name] = n.index;
            } else if (t == '#') {
                while (more() && pat[i] != ')') ++i;
                if (more()) ++i;
                return -1;
            } else {
                // inline flags: (?i) (?x) (?-i) (?i:...)
                bool on = true;
                bool oldIcase = icase, oldExt = extended;
                while (more() && pat[i] != ')' && pat[i] != ':') {
                    char f = pat[i++];
                    if (f == '-') on = false;
                    else if (f == 'i') icase = on;
                    else if (f == 'x') extended = on;
                }
                if (more() && pat[i] == ')') { ++i; return -1; }  // applies to the rest of the enclosing group
                if (more() && pat[i] == ':') ++i;
                n.kind = Node::NonCap;
                int body = parseAlt();
                if (more() && pat[i] == ')') ++i; else fail("missing )");
                icase = oldIcase; extended = oldExt;
                n.kids = {body};
                return add(std::move(n));
            }
        } else {
            n.kind = Node::Group; n.index = ++re.groupCount_;
        }
        bool savedIcase = icase, savedExt = extended;
        int body = parseAlt();
        if (more() && pat[i] == ')') ++i; else fail("missing )");
        icase = savedIcase; extended = savedExt;
        n.kids = {body};
        return add(std::move(n));
    }
};

std::shared_ptr<OnigRegex> OnigRegex::compile(const std::string& pattern, std::string& error) {
    std::shared_ptr<OnigRegex> re(new OnigRegex());
    Compiler c(pattern, *re);
    int root = c.parseAlt();
    if (c.error.empty() && c.i < pattern.size()) c.fail("unmatched )");
    if (!c.error.empty()) { error = c.error; return nullptr; }
    re->root_ = root;
    re->analyze();
    return re;
}

// The bytes a match can start with. Lets search() skip positions that cannot begin a match instead of running the
// backtracking matcher at every byte. A pattern that can match the empty string has no such set.
void OnigRegex::analyze() {
    std::function<void(int, bool*, bool&)> walk = [&](int id, bool* bits, bool& nullable) {
        const Node& n = *nodes_[static_cast<size_t>(id)];
        switch (n.kind) {
            case Node::Look: if (!n.behind && !n.negative) { walk(n.kids[0], bits, nullable); return; } nullable = true; return;   // what must follow is also what must start here
            case Node::Empty: case Node::Anchor: nullable = true; return;
            case Node::Backref: for (int b = 0; b < 256; ++b) bits[b] = true; nullable = true; return;
            case Node::Str: { nullable = false; const int c = static_cast<unsigned char>(n.str[0]); bits[c] = true; if (n.icase) bits[std::toupper(c)] = true; return; }
            case Node::Char: {
                nullable = false;
                if (n.ch < 128) {
                    bits[n.ch] = true;
                    if (n.icase && std::isalpha(static_cast<int>(n.ch))) { bits[std::tolower(static_cast<int>(n.ch))] = true; bits[std::toupper(static_cast<int>(n.ch))] = true; }
                } else {
                    uint32_t c = n.ch;
                    unsigned lead = c < 0x800 ? (0xC0 | (c >> 6)) : c < 0x10000 ? (0xE0 | (c >> 12)) : (0xF0 | (c >> 18));
                    bits[lead & 0xFF] = true;
                }
                return;
            }
            case Node::Any: nullable = false; for (int b = 0; b < 256; ++b) if (b != '\n') bits[b] = true; return;
            case Node::Class: {
                nullable = false;
                for (size_t b = 0; b < 128; ++b) if (n.ascii[b]) bits[b] = true;
                for (int b = 128; b < 256; ++b) bits[b] = true;
                return;
            }
            case Node::Seq: {
                nullable = true;
                for (int kid : n.kids) { bool kn = false; walk(kid, bits, kn); if (!kn) { nullable = false; break; } }
                return;
            }
            case Node::Alt: {
                nullable = false;
                for (int kid : n.kids) { bool kn = false; walk(kid, bits, kn); nullable = nullable || kn; }
                return;
            }
            case Node::Group: case Node::NonCap: case Node::Atomic: walk(n.kids[0], bits, nullable); return;
            case Node::Repeat: { bool kn = false; walk(n.kids[0], bits, kn); nullable = n.min == 0 || kn; return; }
        }
        for (int b = 0; b < 256; ++b) bits[b] = true;
        nullable = true;
    };
    bool bits[256] = {};
    bool nullable = false;
    if (root_ >= 0) walk(root_, bits, nullable);
    firstKnown_ = root_ >= 0 && !nullable;
    if (firstKnown_) std::copy(bits, bits + 256, first_);
    // The bytes a lookbehind's body can span, so it is tried only where it could end at the current position.
    constexpr int kUnbounded = 256;   // more than a lookbehind ever looks back
    std::function<std::pair<int, int>(int)> width = [&](int id) -> std::pair<int, int> {
        const Node& n = *nodes_[static_cast<size_t>(id)];
        switch (n.kind) {
            case Node::Empty: case Node::Anchor: case Node::Look: return {0, 0};
            case Node::Char: return {1, n.ch < 128 ? 1 : 4};
            case Node::Str: return {static_cast<int>(std::min<size_t>(n.str.size(), kUnbounded)), static_cast<int>(std::min<size_t>(n.str.size(), kUnbounded))};
            case Node::Any: case Node::Class: return {1, 4};
            case Node::Backref: return {0, kUnbounded};
            case Node::Group: case Node::NonCap: case Node::Atomic: return width(n.kids[0]);
            case Node::Seq: { std::pair<int, int> sum{0, 0}; for (int kid : n.kids) { auto w = width(kid); sum = {std::min(sum.first + w.first, kUnbounded), std::min(sum.second + w.second, kUnbounded)}; } return sum; }
            case Node::Alt: { std::pair<int, int> any{kUnbounded, 0}; for (int kid : n.kids) { auto w = width(kid); any = {std::min(any.first, w.first), std::max(any.second, w.second)}; } return any; }
            case Node::Repeat: { auto w = width(n.kids[0]); return {std::min(w.first * std::min(n.min, kUnbounded), kUnbounded), n.max < 0 ? kUnbounded : std::min(w.second * std::min(n.max, kUnbounded), kUnbounded)}; }
        }
        return {0, kUnbounded};
    };
    for (auto& node : nodes_) {
        if (node->kind == Node::Look && node->behind) std::tie(node->min, node->max) = width(node->kids[0]);
        if (node->kind != Node::Alt) continue;
        for (int kid : node->kids) {
            bool kidBits[256] = {}, kidNullable = false;
            walk(kid, kidBits, kidNullable);
            std::bitset<256> set;
            if (kidNullable) set.set(); else for (size_t b = 0; b < 256; ++b) set[b] = kidBits[b];
            node->starts.push_back(set);
        }
    }
}

namespace {

// What to do after a part has matched. It only points at the caller's lambda, which outlives every use of it.
struct Cont {
    const void* self;
    bool (*call)(const void*, size_t);
    template <class F, class = std::enable_if_t<!std::is_same_v<std::decay_t<F>, Cont>>>
    Cont(const F& f) : self(&f), call([](const void* s, size_t p) { return (*static_cast<const F*>(s))(p); }) {}
    bool operator()(size_t p) const { return call(self, p); }
};

struct Matcher {
    const std::vector<std::unique_ptr<Node>>& nodes;
    const std::string& text;
    size_t anchor;
    std::vector<std::pair<long, long>>& caps;
    long steps = 0;

    // Parts with one possible outcome are matched in place; the rest are given the remaining parts to try.
    bool seq(const std::vector<int>& kids, size_t idx, size_t pos, const Cont& k) {
        for (; idx < kids.size(); ++idx) {
            const Node& n = *nodes[static_cast<size_t>(kids[idx])];
            if (!single(n.kind)) break;
            if (++steps > 2000000 || !step(n, pos)) return false;
        }
        if (idx == kids.size()) return k(pos);
        if (idx + 1 == kids.size()) return run(kids[idx], pos, k);
        return run(kids[idx], pos, [&](size_t p) { return seq(kids, idx + 1, p, k); });
    }

    static bool single(Node::Kind kind) { return kind != Node::Seq && kind != Node::Alt && kind != Node::Group && kind != Node::NonCap && kind != Node::Repeat; }

    bool charEq(uint32_t a, uint32_t b, bool icase) {
        if (a == b) return true;
        if (icase && a < 128 && b < 128) return std::tolower(static_cast<int>(a)) == std::tolower(static_cast<int>(b));
        return false;
    }

    bool run(int id, size_t pos, const Cont& k) {
        if (++steps > 2000000) return false;  // runaway backtracking
        const Node& n = *nodes[static_cast<size_t>(id)];
        switch (n.kind) {
            case Node::Seq: return seq(n.kids, 0, pos, k);
            case Node::Alt:
                for (size_t i = 0; i < n.kids.size(); ++i) {
                    if (pos < text.size() ? !n.starts[i][static_cast<unsigned char>(text[pos])] : !n.starts[i].all()) continue;
                    if (run(n.kids[i], pos, k)) return true;
                }
                return false;
            case Node::NonCap: return run(n.kids[0], pos, k);
            case Node::Group: {
                size_t idx = static_cast<size_t>(n.index);
                return run(n.kids[0], pos, [&](size_t p) {
                    auto old = caps[idx];
                    caps[idx] = {static_cast<long>(pos), static_cast<long>(p)};
                    if (k(p)) return true;
                    caps[idx] = old;
                    return false;
                });
            }
            case Node::Repeat: return single(nodes[static_cast<size_t>(n.kids[0])]->kind) ? repeatSingle(n, pos, k) : repeat(n, 0, pos, k);
            default: return step(n, pos) && k(pos);
        }
    }

    // Matches a part that has one possible outcome and moves pos past it.
    bool step(const Node& n, size_t& pos) {
        switch (n.kind) {
            case Node::Empty: return true;
            case Node::Char: {
                if (pos >= text.size()) return false;
                uint32_t cp;
                size_t len = decodeUtf8(text, pos, cp);
                if (!charEq(cp, n.ch, n.icase)) return false;
                pos += len;
                return true;
            }
            case Node::Str: {
                const size_t len = n.str.size();
                if (pos > text.size() || text.size() - pos < len) return false;
                if (!n.icase) { if (std::memcmp(text.data() + pos, n.str.data(), len) != 0) return false; }
                else for (size_t j = 0; j < len; ++j) { const unsigned char c = static_cast<unsigned char>(text[pos + j]); if (c >= 128 || std::tolower(c) != static_cast<unsigned char>(n.str[j])) return false; }
                pos += len;
                return true;
            }
            case Node::Any: {
                if (pos >= text.size() || text[pos] == '\n') return false;
                uint32_t cp;
                pos += decodeUtf8(text, pos, cp);
                return true;
            }
            case Node::Class: {
                if (pos >= text.size()) return false;
                uint32_t cp;
                size_t len = decodeUtf8(text, pos, cp);
                if (cp < 128 ? !n.ascii[cp] : !classMatches(n.set, cp, n.icase)) return false;
                pos += len;
                return true;
            }
            case Node::Atomic: return run(n.kids[0], pos, [&](size_t p) { pos = p; return true; });
            case Node::Look: {
                bool ok = false;
                if (!n.behind) {
                    ok = run(n.kids[0], pos, [](size_t) { return true; });
                } else if (static_cast<size_t>(n.min) <= pos) {
                    const size_t furthest = std::min<size_t>(static_cast<size_t>(n.max), 255), lowest = pos > furthest ? pos - furthest : 0;
                    for (size_t s = pos - static_cast<size_t>(n.min) + 1; s-- > lowest && !ok;) ok = run(n.kids[0], s, [&](size_t p) { return p == pos; });
                }
                return ok != n.negative;
            }
            case Node::Anchor: {
                bool ok = false;
                switch (n.index) {
                    case BOL: ok = pos == 0 || (text[pos - 1] == '\n' && pos < text.size()); break;   // like Oniguruma: not after a final newline
                    case EOL: ok = pos == text.size() || text[pos] == '\n'; break;
                    case BOS: ok = pos == 0; break;
                    case EOS: ok = pos == text.size(); break;
                    case EOSNL: ok = pos == text.size() || (pos + 1 == text.size() && text[pos] == '\n'); break;
                    case WORDB: case NWORDB: {
                        bool before = pos > 0 && isWordByte(static_cast<unsigned char>(text[pos - 1]));
                        bool after = pos < text.size() && isWordByte(static_cast<unsigned char>(text[pos]));
                        ok = (before != after) == (n.index == WORDB);
                        break;
                    }
                    case ANCHOR_G: ok = pos == anchor; break;
                }
                return ok;
            }
            case Node::Backref: {
                size_t idx = static_cast<size_t>(n.index);
                if (idx >= caps.size() || caps[idx].first < 0) return false;
                size_t len = static_cast<size_t>(caps[idx].second - caps[idx].first);
                if (pos + len > text.size()) return false;
                for (size_t j = 0; j < len; ++j)
                    if (!charEq(static_cast<unsigned char>(text[static_cast<size_t>(caps[idx].first) + j]), static_cast<unsigned char>(text[pos + j]), n.icase)) return false;
                pos += len;
                return true;
            }
            default: return false;
        }
    }

    // A repeated part with one possible outcome needs no nesting: walk forward, then give back one at a time.
    bool repeatSingle(const Node& n, size_t pos, const Cont& k) {
        const Node& kid = *nodes[static_cast<size_t>(n.kids[0])];
        const bool oneByte = kid.kind == Node::Any || kid.kind == Node::Class || (kid.kind == Node::Char && kid.ch < 128);
        if (!oneByte) return repeat(n, 0, pos, k);
        int count = 0;
        size_t at = pos;
        const auto fits = [&] { return (n.max < 0 || count < n.max) && at < text.size() && static_cast<unsigned char>(text[at]) < 128; };
        if (n.mode == 1) {
            for (;;) {
                if (at < text.size() && static_cast<unsigned char>(text[at]) >= 128) return repeat(n, count, at, k);
                if (count >= n.min && k(at)) return true;
                if (++steps > 2000000 || !fits() || !step(kid, at)) return false;
                ++count;
            }
        }
        while (fits() && step(kid, at)) ++count;
        steps += count;
        if (at < text.size() && static_cast<unsigned char>(text[at]) >= 128 && (n.max < 0 || count < n.max)) {
            if (repeat(n, count, at, k)) return true;   // continues over characters longer than a byte
            if (count == 0) return false;
            --at; --count;
        }
        for (; count >= n.min; --at, --count) {
            if (steps > 2000000) return false;
            if (k(at)) return true;
            if (count == 0) return false;
        }
        return false;
    }

    bool repeat(const Node& n, int count, size_t pos, const Cont& k) {
        bool canMore = n.max < 0 || count < n.max;
        auto more = [&]() {
            return run(n.kids[0], pos, [&](size_t p) {
                if (p == pos && count >= n.min) return false;  // an empty iteration cannot make progress
                return repeat(n, count + 1, p, k);
            });
        };
        if (count < n.min) return canMore && more();
        if (n.mode == 1) return k(pos) || (canMore && more());
        return (canMore && more()) || k(pos);
    }
};

}  // namespace

bool OnigRegex::search(const std::string& text, size_t from, size_t anchor, Match& out) const {
    Matcher m{nodes_, text, anchor, out.groups, 0};
    for (size_t start = from; start <= text.size(); ++start) {
        if (firstKnown_) {
            if (start >= text.size()) break;   // a match consumes at least one byte
            if (!first_[static_cast<unsigned char>(text[start])]) continue;
        }
        // never begin in the middle of a multi-byte character
        if (start < text.size() && start > 0 && (static_cast<unsigned char>(text[start]) & 0xC0) == 0x80) continue;
        out.groups.assign(static_cast<size_t>(groupCount_) + 1, std::pair<long, long>(-1, -1));
        m.steps = 0;
        size_t endPos = 0;
        if (m.run(root_, start, [&](size_t p) { endPos = p; return true; })) {
            out.groups[0] = {static_cast<long>(start), static_cast<long>(endPos)};
            return true;
        }
    }
    return false;
}
