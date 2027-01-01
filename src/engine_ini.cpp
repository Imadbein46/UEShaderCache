// UEShaderCache - Engine.ini merge
#include "engine_ini.h"
#include <cstring>

namespace usc::ini {

static const char* kBegin = "; >>> UEShaderCache BEGIN (auto-generated, edit UEShaderCache.ini instead)";
static const char* kEnd   = "; <<< UEShaderCache END";

static bool IsBegin(const std::string& l) { return l.find(">>> UEShaderCache BEGIN") != std::string::npos; }
static bool IsEnd  (const std::string& l) { return l.find("<<< UEShaderCache END")   != std::string::npos; }

static std::string Trim(const std::string& s) {
    size_t a = s.find_first_not_of(" \t\r\n"), b = s.find_last_not_of(" \t\r\n");
    return a == std::string::npos ? "" : s.substr(a, b - a + 1);
}

static std::vector<std::string> SplitLines(const std::string& text) {
    std::vector<std::string> lines;
    for (size_t a = 0; a < text.size();) {
        size_t b = text.find('\n', a);
        if (b == std::string::npos) b = text.size();
        std::string l = text.substr(a, b - a);
        if (!l.empty() && l.back() == '\r') l.pop_back();
        lines.push_back(l);
        a = b + 1;
    }
    return lines;
}

// "key=value" (not a comment or header). UE's +-.! array prefixes are ignored.
static bool SplitKV(const std::string& line, KV& out) {
    std::string t = Trim(line);
    if (t.empty() || t[0] == ';' || t[0] == '[') return false;
    size_t eq = t.find('=');
    if (eq == std::string::npos) return false;
    out.key = Trim(t.substr(0, eq));
    if (!out.key.empty() && strchr("+-.!", out.key[0])) out.key.erase(0, 1);
    out.value = Trim(t.substr(eq + 1));
    return !out.key.empty();
}

static bool SameKey(const std::string& a, const std::string& b) { return _stricmp(a.c_str(), b.c_str()) == 0; }

static bool IsCVarSection(const std::string& header) {
    return _stricmp(header.c_str(), "[SystemSettings]") == 0 || _stricmp(header.c_str(), "[ConsoleVariables]") == 0;
}

// Removes our marker blocks. A BEGIN without an END only loses the marker line itself,
// so nothing after it can be deleted by accident.
static std::vector<std::string> StripBlocks(const std::vector<std::string>& in, bool& removed) {
    std::vector<std::string> out;
    for (size_t i = 0; i < in.size(); i++) {
        if (IsEnd(in[i])) { removed = true; continue; }
        if (!IsBegin(in[i])) { out.push_back(in[i]); continue; }
        removed = true;
        size_t j = i + 1;
        while (j < in.size() && !IsEnd(in[j]) && !IsBegin(in[j])) j++;
        if (j >= in.size() || !IsEnd(in[j])) continue;
        i = j;
        // Keys written after our block belonged to our [SystemSettings]; keep them there.
        for (size_t k = j + 1; k < in.size(); k++) {
            std::string t = Trim(in[k]);
            if (t.empty() || t[0] == ';') continue;
            if (t[0] != '[') out.push_back("[SystemSettings]");
            break;
        }
    }
    return out;
}

Result Merge(const std::string& original, const std::vector<KV>& wanted,
             const std::vector<KV>& previous, const std::string& comment) {
    Result r;
    r.bytes = original;

    enum { ANSI, UTF8BOM, UTF16LE } enc = ANSI;
    std::string text = original;
    if (original.size() >= 2 && original.compare(0, 2, "\xFF\xFE") == 0) {
        enc = UTF16LE;
        std::wstring w((original.size() - 2) / 2, L'\0');
        memcpy(&w[0], original.data() + 2, w.size() * sizeof(wchar_t));
        text = Narrow(w);
    } else if (original.size() >= 2 && original.compare(0, 2, "\xFE\xFF") == 0) {
        r.ok = false; // big-endian: UE never writes it, so do not guess
        return r;
    } else if (original.size() >= 3 && original.compare(0, 3, "\xEF\xBB\xBF") == 0) {
        enc = UTF8BOM;
        text = original.substr(3);
    }

    bool removed = false;
    std::vector<std::string> lines = StripBlocks(SplitLines(text), removed);

    // Drop our own lines that lost their markers, and note which keys are the user's.
    std::vector<std::string> kept, userKeys;
    bool inSection = false;
    for (const auto& l : lines) {
        std::string t = Trim(l);
        if (!t.empty() && t[0] == '[') inSection = IsCVarSection(t);
        KV kv;
        if (inSection && SplitKV(l, kv)) {
            bool ours = false;
            for (const auto& p : previous)
                if (SameKey(p.key, kv.key) && p.value == kv.value) { ours = true; break; }
            if (ours) { removed = true; continue; }
            userKeys.push_back(kv.key);
        }
        kept.push_back(l);
    }

    for (const auto& w : wanted) {
        bool user = false;
        for (const auto& k : userKeys) if (SameKey(k, w.key)) { user = true; break; }
        if (user) r.keptUser.push_back(w.key);
        else      r.injected.push_back(w);
    }

    if (!removed && r.injected.empty()) return r; // nothing of ours to add or take away

    while (!kept.empty() && Trim(kept.back()).empty()) kept.pop_back();
    std::string out;
    for (const auto& l : kept) out += l + "\r\n";
    if (!r.injected.empty()) {
        if (!out.empty()) out += "\r\n";
        out += std::string(kBegin) + "\r\n";
        if (!comment.empty()) out += "; " + comment + "\r\n";
        out += "[SystemSettings]\r\n";
        for (const auto& kv : r.injected) out += kv.key + "=" + kv.value + "\r\n";
        out += std::string(kEnd) + "\r\n";
    }

    if (enc == UTF16LE) {
        std::wstring w = Widen(out);
        r.bytes = "\xFF\xFE";
        r.bytes.append((const char*)w.data(), w.size() * sizeof(wchar_t));
    } else if (enc == UTF8BOM) {
        r.bytes = "\xEF\xBB\xBF" + out;
    } else {
        r.bytes = out;
    }
    r.changed = r.bytes != original;
    return r;
}

std::string SerializeKeys(const std::vector<KV>& kv) {
    std::string s;
    for (const auto& e : kv) s += e.key + "=" + e.value + "\r\n";
    return s;
}

std::vector<KV> ParseKeys(const std::string& text) {
    std::vector<KV> out;
    for (const auto& l : SplitLines(text)) {
        KV kv;
        if (SplitKV(l, kv)) out.push_back(kv);
    }
    return out;
}

} // namespace usc::ini
