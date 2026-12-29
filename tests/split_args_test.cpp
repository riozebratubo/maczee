// A pin's parameters split into arguments (src/split_args.h).

#include "dil/test/dil_test.h"

#include "src/split_args.h"

#include <string>
#include <vector>

using List = std::vector<std::string>;
using mz::split_args;

DIL_TEST(SplitArgs, at_blanks)
{
    COMPARE(split_args(""), (List{}));
    COMPARE(split_args("   "), (List{}));
    COMPARE(split_args("  --new-window   https://a.b/c "), (List{ "--new-window", "https://a.b/c" }));
}

DIL_TEST(SplitArgs, quotes_hold_blanks_and_go)
{
    COMPARE(split_args("--profile \"My work\" 'a  b'"), (List{ "--profile", "My work", "a  b" }));
    COMPARE(split_args("--dir=\"/Users/me/My files\"/x"), (List{ "--dir=/Users/me/My files/x" }));
    COMPARE(split_args("a \"\" b"), (List{ "a", "", "b" }));
    COMPARE(split_args("\"left open"), (List{ "left open" }));
}

DIL_TEST(SplitArgs, a_backslash_takes_the_next_as_it_is)
{
    COMPARE(split_args("My\\ files \\\"q\\\""), (List{ "My files", "\"q\"" }));
    COMPARE(split_args("\"say \\\"hi\\\" \\n\""), (List{ "say \"hi\" \\n" }));
    COMPARE(split_args("'a\\b' c\\"), (List{ "a\\b", "c\\" }));
}
