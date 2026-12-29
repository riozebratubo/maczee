// A pin's "Parameters" (its Options window) split into the arguments an app
// is started with, as a shell splits a command line: at blanks, but not
// inside "..." or '...'; a backslash takes the next character as it is
// (inside "...", only before " and \; inside '...', never). Nothing is
// expanded: no ~, no $VAR, no *. A quote left open runs to the end.
//
// It includes nothing of the app's: tests/split_args_test.cpp.
#pragma once

#include <string>
#include <vector>

namespace mz {

inline std::vector<std::string> split_args(const std::string& s)
{
    std::vector<std::string> out;
    std::string              arg;
    bool                     in    = false;   // an argument is begun ("" is one, empty)
    char                     quote = 0;
    for (size_t i = 0; i < s.size(); ++i)
    {
        const char c    = s[i];
        const char next = i + 1 < s.size() ? s[i + 1] : 0;
        if (quote)
        {
            if (c == quote)
                quote = 0;
            else if (c == '\\' && quote == '"' && (next == '"' || next == '\\'))
                arg += s[++i];
            else
                arg += c;
        }
        else if (c == ' ' || c == '\t' || c == '\r' || c == '\n')
        {
            if (in)
                out.push_back(std::move(arg));
            arg.clear();
            in = false;
        }
        else
        {
            in = true;
            if (c == '"' || c == '\'')
                quote = c;
            else if (c == '\\' && next)
                arg += s[++i];
            else
                arg += c;
        }
    }
    if (in)
        out.push_back(std::move(arg));
    return out;
}

} // namespace mz
