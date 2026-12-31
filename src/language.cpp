#include "language.h"

#include <QFileInfo>
#include <QHash>

namespace {
QSet<QString> split(const char *list) {
    const QStringList all = QString::fromLatin1(list).split(u' ', Qt::SkipEmptyParts);
    return QSet<QString>(all.begin(), all.end());
}

// "a-z_" is every letter from a to z, and _.
QString spelledOut(const QString &characters) {
    QString all;
    for (qsizetype i = 0; i < characters.size(); ++i) {
        if (i + 2 < characters.size() && characters.at(i + 1) == '-') {
            for (ushort c = characters.at(i).unicode(); c <= characters.at(i + 2).unicode(); ++c)
                all += QChar(c);
            i += 2;
        } else {
            all += characters.at(i);
        }
    }
    return all;
}
}

Rule::Rule(const QString &starts, const QString &open, Token token, int how, const QString &close,
           const QString &inside)
    : starts(spelledOut(starts)), open(open, QRegularExpression::UseUnicodePropertiesOption), token(token), how(how),
      close(close), inside(inside) {}

Rule Rule::followed(const Rule &next) const {
    Rule rule = *this;
    rule.then = std::make_shared<const Rule>(next);
    return rule;
}

void Language::index() {
    Q_ASSERT(rules.size() <= 64);
    // Afresh: one language can start as a copy of another.
    std::fill(std::begin(m_rulesAt), std::end(m_rulesAt), 0);
    m_rulesAnywhere = 0;
    for (int i = 0; i < rules.size(); ++i) {
        const quint64 bit = quint64(1) << i;
        if (rules.at(i).starts.isEmpty()) {
            m_rulesAnywhere |= bit;
            for (quint64 &at : m_rulesAt)
                at |= bit;
        }
        for (const QChar c : rules.at(i).starts)
            m_rulesAt[c.unicode()] |= bit;
    }
}

// The languages Plain colors, and which files are in them.
struct Languages {
    QHash<QString, Language> all;
    QHash<QString, QString> files; // by extension, or by whole name after a =

    static const Languages &known() {
        static const Languages languages;
        return languages;
    }

private:
    using T = Token;
    using R = Rule;
    using L = Language;

    Languages();
    void addConfig();
    void addScripts();
    void addCode();
    void addWeb();
    void addMarkdown();
    void addRest();

    // `named` is its extensions, what else a fence or a shebang may call it,
    // and, after a =, the names of files without one.
    void add(const QString &name, const Language &language, const char *named = "") {
        insert(name, language);
        call(name, named);
    }
    void insert(const QString &name, Language language) {
        language.index();
        all.insert(name, language);
    }
    void call(const QString &name, const char *named) {
        files.insert(name, name);
        for (const QString &each : split(named))
            files.insert(each, name);
    }
    // One with rules and nothing else, often what's inside of another.
    void addInside(const QString &name, Token text, const QVector<Rule> &rules = {}) {
        Language language;
        language.words = false;
        language.text = text;
        language.rules = rules;
        insert(name, language);
    }

    // What many languages share.
    const Rule hash{"#", "#.*", T::Comment};
    const Rule spacedHash{"#", R"((?<!\S)#.*)", T::Comment};
    const Rule slashes{"/", "//.*", T::Comment};
    const Rule slashStar{"/", R"(/\*)", T::Comment, R::Lines, "*/"};
    const Rule nestedSlashStar{"/", R"(/\*)", T::Comment, R::Lines | R::Nests, "*/"};
    const Rule quote{"\"", "\"", T::String, R::Escapes, "\""};
    const Rule apostrophe{"'", "'", T::String, R::Escapes, "'"};
    const Rule carriedQuote{"\"", "\"", T::String, R::Escapes | R::Carried, "\""};
    const Rule carriedApostrophe{"'", "'", T::String, R::Escapes | R::Carried, "'"};
    const Rule longQuote{"\"", "\"", T::String, R::Escapes | R::Lines, "\""};
    const Rule longApostrophe{"'", "'", T::String, R::Escapes | R::Lines, "'"};
    const Rule threeQuotes{"\"", "\"\"\"", T::String, R::Escapes | R::Lines, "\"\"\""};
    const Rule threeApostrophes{"'", "'''", T::String, R::Escapes | R::Lines, "'''"};
    const Rule character{"'", R"('(?:[^'\\]|\\.[^']*+)')", T::String};
    const Rule attribute{"@", R"(@[A-Za-z_][\w.]*)", T::Keyword};
    // A regular expression: / where a value can come, to the next / that
    // isn't in a [set].
    const Rule expression{"/", R"(/(?![*/])(?:[^\\/\[]|\\.|\[(?:[^\]\\]|\\.)*+\])++/\w*)", T::String, R::Value};
};

Languages::Languages() {
    addInside("text", T::None);
    call("text", "txt plaintext");
    addInside("string", T::String);
    addConfig();
    addScripts();
    addCode();
    addWeb();
    addMarkdown();
    addRest();
}

void Languages::addConfig() {
    // hyprlang, INI, .desktop files, systemd units, and every other
    // key = value, with comments after # or ;.
    const Rule variable{"$", R"(\$(?:\{[^}]*\}?|\w+))", T::Constant};
    Language conf;
    // After something else on its line, a # and six or eight hex digits are a
    // color, as in Kitty's "background #1a1b26". The short #rgb stays a
    // comment: "#add" and "#bad" are as likely the first word of one.
    conf.rules = {{"[", R"(\[\[?[^\]]*\]\]?(?=\s*$|\s+[#;])|\[.*\](?=\s*$))", T::Keyword, R::First},
                  {"#", "#.*", T::Comment, R::First},
                  {"#", R"(#(?:[\da-fA-F]{8}|[\da-fA-F]{6})(?![\w.-]))", T::Number},
                  spacedHash,
                  {";", ";.*", T::Comment, R::First}, {";", R"((?<=\]\s);.*)", T::Comment},
                  {"\"", R"re((?<!\w)")re", T::String, R::Escapes, "\""},
                  {"'", R"((?<!\w)')", T::String, R::Escapes, "'"},
                  variable};
    conf.constants = split("true false yes no on off");
    conf.equals = L::First;
    conf.blocks = true;
    conf.comment = "#";
    add("conf", conf,
        "ini cfg desktop directory service timer socket target mount automount path slice scope network netdev link "
        "nspawn env theme hook rules properties preset repo hyprlang tmux ghostty colorscheme colors packages "
        "gitconfig dotenv =config =.gitconfig =gitconfig =.gitmodules =.gitignore =.gitattributes "
        "=.git-blame-ignore-revs =.dockerignore =.npmignore =.prettierignore =.eslintignore =.ignore =.rgignore "
        "=.fdignore =.stignore =.editorconfig =inputrc =.inputrc =mimeapps.list =user-dirs.dirs =.env =makepkg.conf "
        "=.npmrc =.yarnrc =.wgetrc =.curlrc =.ripgreprc =.netrc =.srcinfo =mirrorlist =hosts =fstab =crypttab "
        "=environment =locale.gen =sudoers =crontab =codeowners =qmldir =.ghostty =ssh_config =sshd_config =os-release "
        "=caddyfile =requirements.txt");

    Language toml;
    toml.rules = {{"[", R"(\[\[?(?:[^\]\["',]|"[^"]*"|'[^']*')+\]\]?(?=\s*(?:#|$)))", T::Keyword, R::First},
                  hash,
                  {"\"'", R"((?:"(?:[^"\\]|\\.)*+"|'[^']*+')(?=\s*[.=]))", T::Key, R::First},
                  threeQuotes,
                  {"'", "'''", T::String, R::Lines, "'''"},
                  quote,
                  {"'", "'", T::String, 0, "'"},
                  {"0-9", R"(\d{4}-\d\d-\d\d(?:[T ][\d:.]+(?:Z|[-+]\d\d:\d\d)?)?|\d\d:\d\d(?::[\d.]+)?)", T::Number}};
    toml.constants = split("true false inf nan");
    toml.equals = L::Listed;
    toml.comment = "#";
    add("toml", toml, "=cargo.lock =poetry.lock =uv.lock =pdm.lock =pipfile");

    Language json;
    json.rules = {slashes, slashStar,
                  {"\"", R"("(?:[^"\\]|\\.)*+"(?=\s*:))", T::Key},
                  quote, apostrophe};
    json.constants = split("true false null");
    json.colons = L::Listed;
    json.indent = "  ";
    add("json", json);
    json.comment = "//";
    add("jsonc", json,
        "json json5 jsonl ndjson geojson webmanifest code-workspace ipynb importmap =.babelrc =.eslintrc =.prettierrc "
        "=.jshintrc =.swcrc =composer.lock =flake.lock =bun.lock =deno.lock =pipfile.lock");

    // YAML's values need no quotes, so each is taken whole. Inside [ ] and
    // { } it ends at a comma, elsewhere at the end of the line.
    const auto yaml = [&](const QString &name, const QString &end, const Rule &plain, const QVector<Rule> &more) {
        const QString whole = "(?=\\s*(?:\\s#|$" + end + "))";
        addInside(name, T::None,
                  more + QVector<Rule>{
                      spacedHash,
                      {"\"'", R"((?:"(?:[^"\\]|\\.)*+"|'(?:[^']|'')*+')(?=\s*:))", T::Key},
                      quote, {"'", "'", T::String, 0, "'"},
                      {"[", "\\[", T::None, R::Lines, "]", "yaml-list"},
                      {"{", "\\{", T::None, R::Lines, "}", "yaml-list"},
                      {"&*", R"([&*][^\s,\[\]{}]+)", T::Constant}, {"!", R"(![^\s,\[\]{}]*)", T::Type},
                      {"tTfFyYnNoO~", "(?i:true|false|yes|no|on|off|null|~)" + whole, T::Constant},
                      {"-+.0-9", R"([-+]?\.?\d[\w.:%+-]*(?: \d\d:\d\d[\d:.]*)?)" + whole, T::Number},
                      {":?-", R"([:?-](?=\s|$))", T::None},
                      plain});
    };
    yaml("yaml-list", "|[,\\]}]", {"", R"([^\s,\[\]{}](?:[^,\[\]{}:#]|:(?!\s)|(?<=\S)#)*)", T::None},
         {{"", R"([^\s,\[\]{}"'#:&*!](?:[^,\[\]{}:#]|:(?!\s))*?(?=\s*:(?:\s|$)))", T::Key}});
    yaml("yaml", "", {"", R"(\S(?:[^\s#]|(?<=\S)#|\s+(?!\s|#))*)", T::None},
         {{"-.", R"((?:---|\.\.\.)(?=\s|$))", T::Comment, R::First},
          {"%", "%.*", T::Keyword, R::First},
          {"", R"((?:[^\s#'"\[\]{},&*!|>%@`:?-]|[-:?](?=\S))(?:[^:#]|:(?=\S)|(?<=\S)#)*?(?=\s*:(?:\s|$)))",
           T::Key, R::First},
          {"|>", R"((?<=\brun: |\brun:  |\brun["']: )[|>][-+\d]*(?=\s*(?:#.*)?$))", T::Keyword,
           R::Deeper | R::Below, "", "shell"},
          {"|>", R"([|>][-+\d]*(?=\s*(?:#.*)?$))", T::Keyword, R::Deeper | R::Below, "", "string"}});
    all["yaml"].lead = "-";
    all["yaml"].comment = "#";
    all["yaml"].indent = "  ";
    call("yaml", "yml =procfile =.clang-format =.clang-tidy =.clangd =.yamllint =.gemrc =yarn.lock");

    // niri's, Zellij's.
    Language kdl;
    kdl.rules = {slashes, nestedSlashStar,
                 {"/", "/-", T::Comment},
                 {"r#", "r?(#+)\"", T::String, R::Lines, "\"\\1"},
                 {"#", "#(?:true|false|null|inf|-inf|nan)", T::Constant},
                 threeQuotes, longQuote,
                 {"a-zA-Z_", R"([\w.+-]+(?=(?:[^;{}"]|"[^"]*")*\{))", T::Keyword, R::First},
                 {"a-zA-Z_", R"([\w.+-]+)", T::Key, R::First},
                 {"a-zA-Z_", R"((?<=[{;]\s)[\w.+-]+(?=(?:[^;{}"]|"[^"]*")*\{))", T::Keyword},
                 {"a-zA-Z_", R"((?<=[{;]\s)[\w.+-]+)", T::Key}};
    kdl.constants = split("true false null");
    kdl.equals = L::Argument;
    kdl.comment = "//";
    add("kdl", kdl);

    // Terraform's.
    const Rule template_{"$%", R"([$%]\{)", T::Keyword, R::Pairs | R::Lines, "}", "hcl"};
    Language hcl;
    hcl.rules = {hash, slashes, slashStar,
                 {"\"", "\"", T::String, R::Escapes, "\"", "hcl-string"},
                 {"<", R"(<<[-~]?(\w+)$)", T::String, R::Below | R::Alone, "\\1", "hcl-string"},
                 {"a-z", R"([\w-]+(?=[^={}]*\{\s*(?:(?:#|//).*)?$))", T::Keyword, R::First}};
    hcl.keywords = split("for in if else endif endfor");
    hcl.constants = split("true false null");
    hcl.types = split("string number bool list map set object tuple any");
    hcl.equals = L::Listed;
    hcl.comment = "#";
    hcl.indent = "  ";
    add("hcl", hcl, "tf tfvars terraform");
    addInside("hcl-string", T::String, {{"$%", R"([$%]{2}\{)", T::None}, template_}); // $${ is just a ${

    const Rule placed{"$", R"(\$\{)", T::Keyword, R::Pairs | R::Lines, "}", "nix"};
    Language nix;
    nix.rules = {hash, slashStar,
                 {"\"", "\"", T::String, R::Escapes | R::Lines, "\"", "nix-string"},
                 {"'", "''", T::String, R::Lines, "''", "nix-string"},
                 {"<", R"(<[\w./+-]+>)", T::String}};
    nix.marks = "_-'";
    nix.keywords = split("assert else if in inherit let or rec then with");
    nix.constants = split("true false null builtins");
    nix.definers = split("let");
    nix.equals = L::Listed;
    nix.colons = L::Hugged;
    nix.comment = "#";
    nix.indent = "  ";
    add("nix", nix);
    addInside("nix-string", T::String, {{"'", R"(''[$'\\])", T::None}, placed});
}

void Languages::addScripts() {
    // Shell. What's in "..." is still partly shell, and $(...) in there is
    // all shell again, quotes and all.
    const Rule variable{"$", R"(\$(?:[A-Za-z_]\w*|[0-9@*#?$!_-]))", T::Constant};
    const Rule braces{"$", R"(\$\{)", T::Constant, R::Escapes | R::Pairs, "}", "shell-braces"};
    const Rule command{"$", R"(\$\((?!\())", T::Constant, R::Lines | R::Pairs, ")", "shell"};
    const Rule backticks{"`", "`", T::Constant, R::Lines, "`", "shell"};
    const Rule sum{"$", R"(\$\(\()", T::Constant, R::Pairs, "))", "shell-sum"};
    const Rule text{"\"", "\"", T::String, R::Lines | R::Escapes, "\"", "shell-text"};
    Language shell;
    shell.rules = {spacedHash,
                   {"\\", R"(\\.)", T::None},
                   text,
                   {"'", "'", T::String, R::Lines, "'"},
                   {"$", R"(\$')", T::String, R::Lines | R::Escapes, "'"}, {"$", "\\$(?=\")", T::String},
                   sum, braces, variable,
                   {"(", R"(\(\((?!\())", T::None, R::Pairs, "))", "shell-sum"},
                   {"<", R"((?<!<)<<-?[ \t]*([A-Za-z_]\w*))", T::String, R::Below | R::Alone, "\\1", "shell-heredoc"},
                   {"<", R"((?<!<)<<-?[ \t]*['"\\]([\w.!-]+)['"]?)", T::String, R::Below | R::Alone, "\\1", "string"},
                   {"a-zA-Z_", R"([\w:.-]+(?=\s*\(\s*\)))", T::Key, R::First},
                   {"a-zA-Z_", R"((?<![\w./-])[A-Za-z_]\w*(?=(?:\[[^\]]*\])?\+?=(?![=~])))", T::Key},
                   {"i", R"((?<=\s)in(?=\s|$))", T::Keyword}};
    shell.keywords = split("if then else elif fi for while until do done case esac select function time coproc return "
                           "break continue exit export local readonly declare typeset unset shift source trap set eval "
                           "exec alias");
    shell.definers = split("function");
    shell.constants = split("true false");
    shell.starts = ";&|(){}!`";
    shell.comment = "#";
    add("shell", shell,
        "sh bash zsh ksh dash ash mksh install ebuild eclass bats zsh-theme console shell-session sh-session nix-shell "
        "=.bashrc =.bash_profile =.bash_logout =.bash_aliases =.profile =.zshrc =.zprofile =.zshenv =.zlogin =.zlogout "
        "=bashrc =envs =profile =pkgbuild =apkbuild =.xprofile =.xinitrc =xinitrc =.xsession =.envrc");
    addInside("shell-text", T::String, {sum, command, braces, variable, backticks});
    addInside("shell-heredoc", T::String, {{"\\", R"(\\.)", T::None}, sum, command, braces, variable, backticks});
    addInside("shell-braces", T::Constant, {text, sum, command, braces, backticks});
    Language arithmetic;
    arithmetic.rules = {text, command, braces, variable};
    insert("shell-sum", arithmetic);

    const Rule fishVariable{"$", R"(\$+\w+)", T::Constant};
    Language fish;
    fish.rules = {spacedHash,
                  {"\\", R"(\\.)", T::None},
                  {"\"", "\"", T::String, R::Lines | R::Escapes, "\"", "fish-text"},
                  longApostrophe, fishVariable};
    fish.keywords = split("and begin break builtin case command continue else end exec exit for function if not or "
                          "return set source switch while");
    fish.contextual = split("in");
    fish.definers = split("function");
    fish.constants = split("true false");
    fish.starts = ";&|(!";
    fish.comment = "#";
    add("fish", fish);
    addInside("fish-text", T::String,
              {{"$", R"(\$\()", T::Constant, R::Lines | R::Pairs, ")", "fish"}, fishVariable});

    Language lua;
    lua.rules = {{"-", R"(--\[(=*)\[)", T::Comment, R::Lines, "]\\1]"},
                 {"-", "--.*", T::Comment},
                 {"[", R"(\[(=*)\[)", T::String, R::Lines, "]\\1]"},
                 quote, apostrophe};
    lua.marks = "_.";
    lua.keywords = split("and break do else elseif end for function goto if in local not or repeat return then until "
                         "while");
    lua.constants = split("true false nil");
    lua.definers = split("function");
    lua.equals = L::Anywhere;
    lua.comment = "--";
    add("lua", lua, "luau rockspec luajit =.luacheckrc");

    Language python;
    python.rules = {hash,
                    {"rRbBfFuUtT", R"((?<!\w)[rRbBfFuUtT]{1,2}(?=["']))", T::String},
                    threeQuotes, threeApostrophes, carriedQuote, carriedApostrophe,
                    {"@", R"(@[\w.]+)", T::Keyword, R::First}};
    python.marks = "_";
    python.capitals = true;
    python.keywords = split("and as assert async await break class continue def del elif else except finally for from "
                            "global if import in is lambda nonlocal not or pass raise return try while with yield");
    python.openers = split("match case");
    python.definers = split("def");
    python.typers = split("class");
    python.constants = split("True False None self cls");
    python.types = split("bool bytearray bytes complex dict float frozenset int list object set str tuple");
    python.equals = L::Argument;
    python.colons = L::Listed;
    python.comment = "#";
    add("python", python,
        "py pyw pyi pyx pxd bzl bazel star uv pypy =sconstruct =wscript =snakefile =tiltfile =build.bazel =workspace");

    // In Ruby and Perl it can also come after a name and a space, with none
    // after it: split /,/.
    const Rule spacedExpression{"/", R"((?<=\w )/(?![\s=/])(?:[^\\/\[]|\\.|\[(?:[^\]\\]|\\.)*+\])++/\w*)", T::String};
    const Rule code{"#", R"(#\{)", T::Keyword, R::Lines | R::Pairs, "}", "ruby"};
    Language ruby;
    ruby.rules = {{"=", "=begin\\b.*", T::Comment, R::First | R::Alone | R::Shared, "=end"},
                  {"_", "__END__$", T::Comment, R::First | R::Lines, "\n"},
                  hash,
                  {"\"", "\"", T::String, R::Lines | R::Escapes, "\"", "ruby-text"},
                  longApostrophe,
                  {"`", "`", T::String, R::Lines | R::Escapes, "`", "ruby-text"},
                  {"%", R"(%[qwis]([(\[{<|!/]))", T::String, R::Lines | R::Escapes | R::Pairs, "\\1"},
                  {"%", R"(%[QWIrx]?([(\[{<|!])(?![\s=]))", T::String,
                   R::Value | R::Lines | R::Escapes | R::Pairs, "\\1", "ruby-text"},
                  {"%", R"(%[QWIrx]([(\[{<|!/]))", T::String, R::Lines | R::Escapes | R::Pairs, "\\1", "ruby-text"},
                  {"<", R"((?|<<[~-]'([^']+)'|<<'(\w+)'))", T::String, R::Below | R::Alone, "\\1", "string"},
                  {"<", R"re((?|<<[~-]"([^"]+)"|<<(?:[~-](?=["`\w])|(?=["`A-Z]))["`]?(\w+)["`]?))re", T::String,
                   R::Below | R::Alone, "\\1", "ruby-text"},
                  expression,
                  spacedExpression,
                  {":", R"((?<![:\w]):(?:[A-Za-z_]\w*[?!]?|"(?:[^"\\]|\\.)*+"|\[\]=?|[+*/<>=!~-]+))", T::Constant},
                  {"@", R"(@@?\w+(?=\s*(?:\|\||&&|[-+*])?=(?![=~>])))", T::Key},
                  {"@", R"(@@?\w+)", T::Constant},
                  {"$", R"(\$(?:\w+|[!@&~0-9*$?:"<>,./;\\]))", T::Constant},
                  {"?", R"((?<=[\s(\[,=])\?(?:\\.|\S)(?=[\s),.\]]|$))", T::String},
                  {"imxounse", R"((?<=[}\])])[imxounse]+(?!\w))", T::String}}; // %r{}i
    ruby.marks = "_";
    ruby.tails = "?!";
    ruby.capitals = true;
    ruby.keywords = split("BEGIN END alias and begin break case class def defined? do else elsif end ensure for if in "
                          "module next not or redo rescue retry return then undef unless until when while yield "
                          "require require_relative raise private protected public attr_accessor attr_reader "
                          "attr_writer");
    ruby.contextual = split("include extend prepend");
    ruby.constants = split("true false nil self super __FILE__ __LINE__ __dir__ __method__");
    ruby.definers = split("def");
    ruby.typers = split("class module");
    ruby.equals = L::Argument;
    ruby.colons = L::Hugged;
    ruby.notEquals = "=~>";
    ruby.comment = "#";
    ruby.indent = "  ";
    add("ruby", ruby,
        "rb rake gemspec ru jbuilder podspec builder rabl thor rbi irb jruby =gemfile =rakefile =guardfile "
        "=vagrantfile =brewfile =capfile =podfile =fastfile =appfile =dangerfile =puppetfile =.irbrc =.pryrc "
        "=.simplecov");
    addInside("ruby-text", T::String, {code});

    // Perl. Quoting comes in any brackets, or none.
    const Rule perlVariable{"$@%", R"(\$\#?\{?\^?\w+\}?|[@%]\{?\w+\}?(?![\w%])|\$[&`'"+!/\\,;.:|?~=0-9@$<>()\[\]-])",
                            T::Constant};
    Language perl;
    perl.rules = {{"=", R"(^=[a-zA-Z]\w*.*)", T::Comment, R::First | R::Alone | R::Shared, "=cut"},
                  {"_", "__(?:END|DATA)__$", T::Comment, R::First | R::Lines, "\n"},
                  {"$@%", R"([$@%](?:\w|::)+(?=(?:\[[^\]]*\]|\{[^}]*\})?\s*(?:\|\||//|&&|[-+*.])?=(?![=~>])))", T::Key},
                  perlVariable,
                  hash,
                  {"\"", "\"", T::String, R::Lines | R::Escapes, "\"", "perl-text"},
                  longApostrophe,
                  {"`", "`", T::String, R::Lines | R::Escapes, "`", "perl-text"},
                  {"qm", R"((?<![\w$@%>-])(?:q[qwrx]?|m)\s*([(\[{<|!/#,])(?!\s*(?:=>|,)))", T::String,
                   R::Lines | R::Escapes | R::Pairs, "\\1"},
                  {"sty", R"((?<![\w$@%>{-])(?:s|tr|y)([/|!#,])(?:[^\\]|\\.)*?\1(?:[^\\]|\\.)*?\1\w*)", T::String},
                  {"sty", R"((?<![\w$@%>{-])(?:s|tr|y)\s*\{(?:[^\\{}]|\\.|\{[^{}]*\})*\}\s*)"
                          R"(\{(?:[^\\{}]|\\.|\{[^{}]*\})*\}\w*)", T::String},
                  {"<", R"(<<~?'\s*([^']+)')", T::String, R::Below | R::Alone, "\\1", "string"},
                  {"<", R"re((?|<<~?"\s*([^"]+)"|<<~?([A-Z_]\w*)))re", T::String, R::Below | R::Alone, "\\1", "perl-text"},
                  expression, spacedExpression};
    perl.marks = "_";
    perl.keywords = split("if elsif else unless while until for foreach do sub return my our local state use no "
                          "package require last next redo goto and or not xor eq ne lt gt le ge cmp BEGIN END die eval "
                          "wantarray");
    perl.constants = split("undef __FILE__ __LINE__ __PACKAGE__ __SUB__");
    perl.definers = split("sub");
    perl.typers = split("package");
    perl.capitals = true;
    perl.comment = "#";
    add("perl", perl, "pl pm pod psgi perl5");
    addInside("perl-text", T::String, {{"$@", R"([$@]\{?\^?\w+\}?|\$[&`'+!/\\,;.@$])", T::Constant}});

    const Rule powershellVariable{"$", R"(\$(?:\{[^}]*\}|[\w:?]+|[$^]))", T::Constant};
    Language powershell;
    powershell.rules = {{"<", "<#", T::Comment, R::Lines, "#>"},
                        hash,
                        {"@", "@\"$", T::String, R::Lines, "\"@", "powershell-text"},
                        {"@", "@'$", T::String, R::Lines, "'@"},
                        {"\"", "\"", T::String, R::Lines, "\"", "powershell-text"},
                        {"'", "'", T::String, R::Lines, "'"},
                        {"`", "`.", T::None},
                        {"$", R"(\$[\w:]+(?=\s*[-+*/]?=))", T::Key},
                        powershellVariable,
                        {"[", R"(\[[A-Z][\w.]*(?:\[\])?\]|\[[a-z]+(?:\[\])?\](?=[$\w]))", T::Type},
                        {"-", R"(-[ic]?(?:eq|ne|gt|ge|lt|le|(?:not)?(?:like|match|contains|in)|replace|split|join|)"
                              R"(is|isnot|as|and|or|not|xor|band|bor|f)\b)", T::Keyword},
                        {"-", R"((?<=\s)-\w+)", T::None},
                        {"A-Za-z", R"([A-Za-z]+-[A-Z]\w+)", T::Key}};
    powershell.anyCase = true;
    powershell.marks = "_-";
    powershell.keywords = split("begin break catch class continue data do dynamicparam else elseif end enum exit "
                                "filter finally for foreach from function hidden if in param process return static "
                                "switch throw trap try until using while");
    powershell.definers = split("function filter");
    powershell.typers = split("class enum");
    powershell.equals = L::Listed;
    powershell.comment = "#";
    add("powershell", powershell, "ps1 psm1 psd1 pwsh");
    addInside("powershell-text", T::String,
              {{"`", "`.", T::None}, {"$", R"(\$\()", T::Constant, R::Lines | R::Pairs, ")", "powershell"},
               powershellVariable});

    Language vim;
    vim.rules = {{"\"", "\".*", T::Comment, R::First},
                 {"\"", R"("(?:[^"\\]|\\.)*+"(?!\w))", T::String},
                 {"'", R"('(?:[^']|'')*+')", T::String},
                 {"\"", R"re((?<=\s)".*)re", T::Comment},
                 {"<", R"(<[A-Za-z][\w-]*>)", T::Constant},
                 {"&", R"(&(?:[gl]:)?[a-z]+)", T::Constant},
                 {"#", R"(#[\da-fA-F]{6}\b)", T::Number},
                 {"cikmrs", R"((?<=\bsyn |\bsyntax )(?:case|clear|cluster|include|iskeyword|keyword|match|region|sync)\b)",
                  T::Keyword},
                 {"a", R"((?<=\) )abort\b)", T::Keyword}};
    vim.marks = "_:#";
    vim.keywords = split("let const unlet if else elseif endif for endfor while endwhile function endfunction return "
                         "try catch finally endtry throw call execute exe echo echom echomsg set setlocal setl "
                         "setglobal map nmap vmap xmap imap omap cmap tmap noremap nnoremap vnoremap xnoremap inoremap "
                         "onoremap cnoremap tnoremap unmap nunmap command autocmd au augroup syntax syn highlight hi "
                         "link source runtime colorscheme filetype packadd plug scriptencoding finish break continue "
                         "def enddef vim9script import export var final silent normal fun func endfun endfunc echohl "
                         "sy");
    vim.contextual = split("in");
    vim.definers = split("function func fun def");
    vim.starts = "|:";
    vim.equals = L::Anywhere;
    vim.notEquals = "=~";
    vim.comment = "\"";
    vim.indent = "  ";
    add("vim", vim, "vimscript viml =.vimrc =vimrc =.gvimrc =.exrc =.ideavimrc =_vimrc");
}

void Languages::addCode() {
    // C and what grew out of it.
    const Rule include{"#", R"(#\s*(?:include|import)\w*)", T::Keyword, R::First};
    const Rule header{"<", R"((?<=include[ \t]|import[ \t]|include)<[^>]+>)", T::String};
    const Rule define{"#", R"(#\s*define\b)", T::Keyword, R::First | R::Names};
    const Rule directive{"#", R"(#\s*[a-z]\w*)", T::Keyword, R::First};
    const Rule prefix{"LuU", R"((?<!\w)(?:u8|[LuU])(?=["']))", T::String};
    const Rule raw{"RLuU", R"re((?<!\w)(?:u8|[LuU])?R"([^()\\\s]{0,16})\()re", T::String, R::Lines, ")\\1\""};
    const Rule separated{"0-9", R"(\d\w*(?:'\w+)+(?:\.[\d']+)?\w*)", T::Number};
    const Rule objectiveString{"@", "@(?=\")", T::String};
    Language c;
    c.rules = {slashes, slashStar, include, header, define, directive, prefix, objectiveString, attribute, carriedQuote,
               character};
    c.marks = "_";
    c.capitals = true;
    c.keywords = split("auto break case const continue default do else enum extern for goto if inline register "
                       "restrict return sizeof static struct switch typedef union volatile while _Alignas _Alignof "
                       "_Atomic _Generic _Noreturn _Static_assert _Thread_local typeof defined __attribute__ __inline "
                       "__inline__ __asm__ __volatile__ __extension__");
    c.types = split("bool char double float int long short signed unsigned void _Bool _Complex size_t ssize_t "
                    "ptrdiff_t intptr_t uintptr_t off_t pid_t time_t int8_t int16_t int32_t int64_t uint8_t uint16_t "
                    "uint32_t uint64_t wchar_t va_list");
    c.typers = split("struct enum union");
    c.constants = split("true false NULL");
    c.equals = L::Anywhere;
    c.colons = L::Hugged;
    c.comment = "//";
    add("c", c);

    Language cpp = c;
    cpp.rules.prepend(separated);
    cpp.rules.prepend(raw);
    cpp.keywords += split("alignas alignof asm catch class co_await co_return co_yield concept consteval constexpr "
                          "constinit const_cast decltype delete dynamic_cast explicit export friend mutable namespace "
                          "new noexcept operator override private protected public reinterpret_cast requires "
                          "static_assert static_cast template throw try typeid typename using virtual thread_local");
    cpp.contextual = split("final");
    cpp.types += split("char8_t char16_t char32_t uchar uint ulong ushort qint8 qint16 qint32 qint64 quint8 quint16 "
                       "quint32 quint64 qreal qsizetype"); // and Qt's
    cpp.typers += split("class");
    cpp.constants += split("nullptr this");
    add("cpp", cpp, "cc cxx c++ h hh hpp hxx h++ ipp inl tpp ino m mm metal cu objc objective-c objectivec");

    Language glsl = c;
    glsl.keywords += split("attribute uniform varying in out inout layout precision highp mediump lowp flat smooth "
                           "discard buffer shared invariant subroutine");
    glsl.types += split("vec2 vec3 vec4 ivec2 ivec3 ivec4 uvec2 uvec3 uvec4 bvec2 bvec3 bvec4 dvec2 dvec3 dvec4 mat2 "
                        "mat3 mat4 mat2x3 mat3x4 mat4x3 uint sampler1D sampler2D sampler3D samplerCube sampler2DArray "
                        "image2D float2 float3 float4 float4x4");
    add("glsl", glsl, "vert frag geom comp tesc tese vsh fsh shader hlsl wgsl");

    Language java;
    java.rules = {slashes, slashStar, threeQuotes, quote, character, attribute};
    java.marks = "_$";
    java.capitals = true;
    java.keywords = split("abstract assert break case catch class const continue default do else enum extends final "
                          "finally for goto if implements import instanceof interface native new package private "
                          "protected public return static strictfp switch synchronized throw throws transient try "
                          "volatile while");
    java.contextual = split("exports module non-sealed permits record requires sealed var yield");
    java.types = split("boolean byte char double float int long short void");
    java.typers = split("class interface enum record");
    java.constants = split("true false null this super");
    java.equals = L::Anywhere;
    java.colons = L::Hugged;
    java.comment = "//";
    add("java", java);

    Language csharp = java;
    csharp.rules = {slashes, slashStar, directive,
                    {"@$", R"(\$*@?\$*(?=")(?<=[@$]))", T::String},
                    {"\"", R"("""+)", T::String, R::Lines, "\"\"\""},
                    {"\"", R"re((?<=@)"|(?<=@\$)")re", T::String, R::Lines, "\"", "csharp-verbatim"},
                    quote, character};
    csharp.marks = "_";
    csharp.keywords = split("abstract as base break case catch checked class const continue default delegate do else "
                            "enum event explicit extern finally fixed for foreach goto if implicit in interface "
                            "internal is lock namespace new operator out override params private protected public "
                            "readonly ref return sealed sizeof stackalloc static struct switch throw try typeof "
                            "unchecked unsafe using virtual volatile while get set init");
    csharp.contextual = split("async await file from global partial record required select var when where with yield");
    csharp.types = split("bool byte char decimal double dynamic float int long nint nuint object sbyte short string "
                         "uint ulong ushort void");
    csharp.typers = split("class interface enum struct record");
    add("csharp", csharp, "cs csx c#");
    addInside("csharp-verbatim", T::String, {{"\"", "\"\"", T::None}});

    const Rule dollar{"$", R"(\$\w+)", T::Constant};
    Language kotlin = java;
    kotlin.rules = {slashes, nestedSlashStar,
                    {"\"", "\"\"\"", T::String, R::Lines, "\"\"\"", "kotlin-text"},
                    {"\"", "\"", T::String, R::Escapes, "\"", "kotlin-text"}, character, attribute,
                    {"`", "`[^`]+`", T::None}};
    kotlin.keywords = split("abstract as break by catch class companion const constructor continue crossinline do else "
                            "enum expect external final finally for fun if import in infix inline interface internal "
                            "is lateinit noinline object operator override package private protected public reified "
                            "return sealed suspend tailrec throw try typealias val var vararg when while");
    kotlin.contextual = split("annotation data init inner open out actual value where get set");
    kotlin.definers = split("fun val var");
    kotlin.typers = split("class interface object typealias");
    kotlin.types = {};
    kotlin.equals = L::Listed;
    add("kotlin", kotlin, "kt kts");
    addInside("kotlin-text", T::String, {{"$", R"(\$\{)", T::Keyword, R::Lines | R::Pairs, "}", "kotlin"}, dollar});

    Language groovy = java;
    groovy.rules = {slashes, slashStar, {"#", "#!.*", T::Comment, R::Top},
                    {"\"", "\"\"\"", T::String, R::Escapes | R::Lines, "\"\"\"", "groovy-text"}, threeApostrophes,
                    {"\"", "\"", T::String, R::Escapes, "\"", "groovy-text"}, apostrophe, attribute};
    groovy.keywords += split("as def in trait");
    groovy.definers = split("def");
    add("groovy", groovy, "gradle gvy =jenkinsfile");
    addInside("groovy-text", T::String, {{"$", R"(\$\{)", T::Keyword, R::Lines | R::Pairs, "}", "groovy"}, dollar});

    Language scala = kotlin;
    scala.rules = {slashes, nestedSlashStar, // only s"..." and the like hold code
                   {"\"", R"re((?<=\w)""")re", T::String, R::Lines, "\"\"\"", "scala-text"},
                   {"\"", R"re((?<=\w)")re", T::String, R::Escapes, "\"", "scala-text"},
                   {"\"", "\"\"\"", T::String, R::Lines, "\"\"\""}, quote, character, attribute};
    scala.keywords = split("abstract case catch class def do else enum extends final finally for given if implicit "
                           "import lazy match new object override package private protected return sealed then throw "
                           "trait try type using val var while with yield");
    scala.contextual = {};
    scala.definers = split("def val var given");
    scala.typers = split("class trait object type enum");
    scala.notEquals = "=>";
    scala.indent = "  ";
    add("scala", scala, "sbt sc");
    addInside("scala-text", T::String, {{"$", R"(\$\{)", T::Keyword, R::Lines | R::Pairs, "}", "scala"}, dollar});

    Language dart = java;
    dart.rules = {slashes, nestedSlashStar,
                  {"r", R"re((?<!\w)r("""|'''))re", T::String, R::Lines, "\\1"},
                  {"r", R"re((?<!\w)r(?:"[^"]*"|'[^']*'))re", T::String},
                  {"\"", "\"\"\"", T::String, R::Escapes | R::Lines, "\"\"\"", "dart-text"},
                  {"'", "'''", T::String, R::Escapes | R::Lines, "'''", "dart-text"},
                  {"\"", "\"", T::String, R::Escapes, "\"", "dart-text"},
                  {"'", "'", T::String, R::Escapes, "'", "dart-text"}, attribute};
    dart.keywords = split("abstract as assert async await base break case catch class const continue covariant default "
                          "deferred do else enum export extends extension external factory final finally for get hide "
                          "if implements import in interface is late library mixin new on operator part required "
                          "rethrow return sealed set show static switch sync throw try typedef var when while with "
                          "yield");
    dart.contextual = {};
    dart.types = split("bool double dynamic int num void");
    dart.typers = split("class enum extension mixin typedef");
    dart.notEquals = "=>";
    dart.indent = "  ";
    add("dart", dart);
    addInside("dart-text", T::String, {{"$", R"(\$\{)", T::Keyword, R::Lines | R::Pairs, "}", "dart"}, dollar});

    Language swift = kotlin;
    const Rule placed{"\\", R"(\\#?\()", T::Keyword, R::Lines | R::Pairs, ")", "swift"};
    swift.rules = {slashes, nestedSlashStar,
                   {"#", R"re((#+)")re", T::String, 0, "\"\\1"},
                   {"\"", "\"\"\"", T::String, R::Lines, "\"\"\"", "swift-text"},
                   {"\"", "\"", T::String, 0, "\"", "swift-text"},
                   attribute,
                   {"#", R"(#\w+)", T::Keyword},
                   {"`", "`[^`]+`", T::None},
                   {".", R"(\.(?:init|self|default)\b)", T::None}};
    swift.keywords = split("any as associatedtype async await break case catch class continue convenience default "
                           "defer deinit do dynamic else enum extension fallthrough fileprivate final for func guard "
                           "if import in indirect infix init inout internal is lazy let mutating nonisolated "
                           "nonmutating operator override postfix precedencegroup prefix private protocol public "
                           "repeat required rethrows return some static struct subscript switch throw throws try "
                           "typealias unowned var weak where while");
    swift.contextual = split("actor open optional isolated macro get set didSet willSet");
    swift.constants = split("true false nil self super Self");
    swift.definers = split("func let var case");
    swift.typers = split("class struct enum protocol extension actor typealias associatedtype");
    swift.marks = "_";
    add("swift", swift);
    addInside("swift-text", T::String, {placed, {"\\", R"(\\.)", T::None}});

    Language go;
    go.rules = {slashes, slashStar, quote, {"`", "`", T::String, R::Lines, "`"}, character,
                {"a-zA-Z_", R"((?<=\) )\w+(?=[\[(]))", T::Key}}; // a method, after what it's of
    go.marks = "_";
    go.keywords = split("break case chan const continue default defer else fallthrough for func go goto if import "
                        "interface map package range return select struct switch type var");
    go.types = split("any bool byte comparable complex64 complex128 error float32 float64 int int8 int16 int32 int64 "
                     "rune string uint uint8 uint16 uint32 uint64 uintptr");
    go.constants = split("true false nil iota");
    go.definers = split("func var const");
    go.typers = split("type");
    go.equals = L::Listed;
    go.colons = L::Hugged;
    go.comment = "//";
    go.indent = "\t";
    add("go", go, "golang =go.mod =go.work");

    Language rust;
    rust.rules = {slashes, nestedSlashStar,
                  {"rbc", R"re((?<!\w)[bc]?r(#*)")re", T::String, R::Lines, "\"\\1"},
                  {"bc", R"((?<!\w)[bc](?=["']))", T::String},
                  longQuote, character,
                  {"'", R"('\w+)", T::Constant},
                  {"#", R"(#!?\[\w+(?:::\w+)*)", T::Keyword}, {"a", R"((?<=\.)await\b)", T::Keyword}};
    rust.marks = "_";
    rust.capitals = true;
    rust.keywords = split("as async await break const continue crate dyn else enum extern fn for if impl in let loop "
                          "match mod move mut pub ref return static struct super trait type unsafe use where while "
                          "yield");
    rust.contextual = split("union");
    rust.types = split("bool char f32 f64 i8 i16 i32 i64 i128 isize str u8 u16 u32 u64 u128 usize");
    rust.constants = split("true false self Self");
    rust.definers = split("fn let const static mod");
    rust.typers = split("struct enum trait type union");
    rust.equals = L::Listed;
    rust.colons = L::Hugged;
    rust.notEquals = "=>";
    rust.comment = "//";
    add("rust", rust, "rs");

    Language zig = rust;
    zig.rules = {slashes, {"\\", R"(\\\\.*)", T::String}, quote, character, attribute};
    zig.keywords = split("addrspace align allowzero and anyframe asm async await break callconv catch comptime const "
                         "continue defer else enum errdefer error export extern fn for if inline linksection noalias "
                         "noinline nosuspend opaque or orelse packed pub resume return struct suspend switch test "
                         "threadlocal try union unreachable usingnamespace var volatile while");
    zig.contextual = {};
    zig.types = split("anyerror anyopaque anytype bool comptime_float comptime_int f16 f32 f64 f80 f128 i8 i16 i32 i64 "
                      "i128 isize noreturn type u1 u8 u16 u32 u64 u128 usize void c_int c_uint c_long c_char");
    zig.constants = split("true false null undefined");
    zig.definers = split("fn const var");
    zig.typers = {};
    zig.equals = L::First;
    add("zig", zig, "zon");

    Language proto = java;
    proto.rules = {slashes, slashStar, quote, apostrophe};
    proto.keywords = split("syntax edition package import option message enum service rpc returns stream oneof map "
                           "repeated optional required reserved extensions extend to max public weak");
    proto.contextual = {};
    proto.types = split("bool bytes double fixed32 fixed64 float int32 int64 sfixed32 sfixed64 sint32 sint64 string "
                        "uint32 uint64");
    proto.typers = split("message enum service");
    proto.definers = split("rpc");
    proto.constants = split("true false");
    proto.indent = "  ";
    add("proto", proto, "protobuf");
}

void Languages::addWeb() {
    // JavaScript and TypeScript, with or without tags in them.
    const Rule entity{"&", R"(&#?\w+;)", T::Constant};
    const Rule closingName{"", "", T::Keyword, R::Lines, ">"};
    const auto script = [&](const QString &name, bool typed, bool tags, const char *named) {
        const Rule code{"{", R"(\{)", T::Keyword, R::Lines | R::Pairs, "}", name};
        // <Tag ...>, what's in it up to </, and its name again up to >.
        const auto element = [&](int how) {
            return Rule{"<", R"(<(?![\w$]+\s*(?:,|extends\b))(?=[\w$>])[\w$.:-]*(?:<(?:[^<>]|<[^<>]*>)*>(?=[\s/]|$))?)",
                        T::Keyword, how | R::Lines, ">", name + "-tag"}
                .followed(Rule{"", "", T::Keyword, R::Lines, "</", name + "-children"}.followed(closingName));
        };
        Language language;
        language.rules = {{"#", "#!.*", T::Comment, R::Top}, slashes, slashStar, expression,
                          {"`", "`", T::String, R::Escapes | R::Lines, "`", name + "-template"},
                          carriedQuote, carriedApostrophe,
                          {"@", R"(@[\w$.]+)", T::Keyword}};
        if (tags)
            language.rules.append(element(R::Value));
        language.marks = "_$";
        language.capitals = true;
        language.keywords = split("break case catch class const continue debugger default delete do else export "
                                  "extends finally for function if import in instanceof let new return switch throw "
                                  "try typeof var void while with yield await");
        language.contextual = split("as async from of static get set");
        language.definers = split("const let var function");
        language.typers = split("class");
        language.constants = split("true false null undefined NaN Infinity this super");
        if (typed) {
            language.keywords += split("enum");
            language.contextual += split("abstract accessor asserts declare implements infer interface is keyof module "
                                         "namespace out override private protected public readonly satisfies type "
                                         "unique");
            language.typers += split("interface enum type");
            language.definers += split("namespace");
            language.types = split("any bigint boolean never number object string symbol unknown");
        }
        language.equals = Language::Listed;
        language.colons = Language::Hugged;
        language.notEquals = "=>";
        language.comment = "//";
        language.indent = "  ";
        add(name, language, named);
        addInside(name + "-template", T::String, {{"$", R"(\$\{)", T::Keyword, R::Lines | R::Pairs, "}", name}});
        if (tags) {
            addInside(name + "-tag", T::None,
                      {slashes, slashStar,
                       {"\"", "\"", T::String, R::Lines, "\""}, {"'", "'", T::String, R::Lines, "'"},
                       {"/", "/>", T::Keyword, R::Ends}, code,
                       {"", R"([^\s"'<>/={}]+)", T::Key}});
            addInside(name + "-children", T::None, {element(0), code, entity});
            all[name + "-children"].comment = "{/*";
        }
    };
    script("javascript", false, true, "js mjs cjs jsx es6 node ecmascript");
    script("typescript", true, false, "ts mts cts deno bun ts-node");
    script("tsx", true, true, "");

    // QML: JavaScript, with types before names.
    Language qml = all.value("javascript");
    qml.rules.removeLast();
    for (Rule &rule : qml.rules) // its strings can be shaders, or more QML
        if (rule.how & R::Carried)
            rule.how |= R::Lines;
    qml.keywords += split("property signal readonly required alias component pragma");
    qml.keywords -= split("default");
    qml.contextual += split("default on");
    qml.types = split("bool color date double enumeration font int list matrix4x4 point quaternion real rect size "
                      "string url variant vector2d vector3d vector4d void");
    qml.definers += split("property signal");
    qml.typers += split("component enum");
    qml.indent = "    ";
    add("qml", qml, "qmltypes");

    Language graphql;
    graphql.rules = {hash, threeQuotes, quote, {"$", R"(\$\w+)", T::Constant}, attribute};
    graphql.marks = "_";
    graphql.capitals = true;
    graphql.keywords = split("query mutation subscription fragment on extend implements repeatable schema directive "
                             "scalar");
    graphql.contextual = split("type interface union enum input");
    graphql.typers = split("type interface union enum input scalar");
    graphql.definers = split("query mutation subscription fragment");
    graphql.constants = split("true false null");
    graphql.colons = L::Hugged;
    graphql.comment = "#";
    graphql.indent = "  ";
    add("graphql", graphql, "gql graphqls");

    // CSS, and what compiles to it.
    Language css;
    css.rules = {slashStar, carriedQuote, carriedApostrophe,
                 {"@", R"(@else if\b|@[\w.-]*)", T::Keyword},
                 {"#", R"(#(?:[\da-fA-F]{8}|[\da-fA-F]{6}|[\da-fA-F]{3})(?![\da-fA-F]))", T::Number},
                 {"-", R"(--[\w-]+(?=\s*:))", T::Key},
                 {"-", R"(--[\w-]+)", T::Constant},
                 {"!", R"(!\s*[a-z]+)", T::Keyword}};
    css.colons = L::Listed;
    css.comment = "/*";
    add("css", css, "pcss postcss");
    css.rules = QVector<Rule>{{"/", R"((?<![:(])//.*)", T::Comment},
                              {"$", R"(\$[\w-]+(?=\s*:))", T::Key},
                              {"$", R"(\$[\w-]+)", T::Constant},
                              {"#", R"(#\{[^}]*\})", T::Constant},
                              {"&", R"(&[\w-]*)", T::Constant}} + css.rules;
    css.comment = "//";
    add("scss", css, "sass less");

    // Markup. `embeds` is what's written into it, which can be anywhere, even
    // in the middle of a tag; `more` only between them.
    const auto markup = [&](const QString &name, const QVector<Rule> &embeds, const QVector<Rule> &more,
                            const char *named) {
        addInside(name + "-value", T::String, embeds + QVector<Rule>{entity});
        addInside(name + "-tag", T::None,
                  embeds + QVector<Rule>{{"\"", "\"", T::String, R::Lines, "\"", name + "-value"},
                                         {"'", "'", T::String, R::Lines, "'", name + "-value"},
                                         {"/?", R"([/?](?=>))", T::Keyword},
                                         {"", R"((?<==)[^\s"'<>{=]+)", T::String},
                                         {"", R"([^\s"'<>/={}]+)", T::Key}});
        // <script>, or <SCRIPT>, but not <script-widget>.
        const auto holding = [&](const QString &tag, const char *with, const char *language) {
            return Rule{"<", "(?i)<" + tag + "(?![\\w:.-])" + with, T::Keyword, R::Lines, ">", name + "-tag"}
                .followed(Rule{"", "", T::Keyword, R::Lines | R::Outright, "</" + tag, language}.followed(closingName));
        };
        QVector<Rule> rules = embeds + more;
        rules += {{"<", "<!--", T::Comment, R::Lines, "-->"},
                  {"<", R"(<!\[CDATA\[)", T::String, R::Lines, "]]>"},
                  {"<", "<![A-Za-z][^>]*>?", T::Keyword}};
        if (name != "xml")
            rules += {holding("script", R"((?=[^>]*\blang=["']?tsx))", "tsx"),
                      holding("script", R"((?=[^>]*\blang=["']?ts))", "typescript"),
                      holding("script", R"((?=[^>]*\btype=["'](?:[\w/+]*json|importmap|speculationrules)))", "json"),
                      holding("script", R"((?=[^>]*\btype=["'](?!module|text/(?:babel|javascript)|application/javascript)))",
                              "text"),
                      holding("script", "", "javascript"),
                      holding("style", R"((?=[^>]*\blang=["']?(?:s[ca]ss|less)))", "scss"),
                      holding("style", "", "css")};
        rules += {{"<", R"(</?[A-Za-z_][\w:.-]*)", T::Keyword, R::Lines, ">", name + "-tag"}, entity};
        addInside(name, T::None, rules);
        all[name].comment = "<!--";
        all[name].indent = "  ";
        call(name, named);
    };
    markup("xml", {}, {{"<", R"(<\?[\w-]+)", T::Keyword, R::Lines, ">", "xml-tag"}},
           "svg plist qrc ui xsd xsl xslt rss atom rdf xaml csproj fsproj vcxproj props targets nuspec resx storyboard "
           "xib gpx kml tmtheme tmlanguage itermcolors xcu opml wsdl glade gir policy iml fxml dae xspf");
    // Jinja's, Liquid's, Handlebars's and Go's templates look alike.
    markup("html", {{"{", R"(\{#.*?#\})", T::Comment}, {"{", R"(\{\{.*?\}\}+|\{%.*?%\})", T::Constant}}, {},
           "htm xhtml shtml hbs handlebars mustache ejs njk liquid jinja jinja2 j2 twig heex");
    markup("erb",
           {{"<", "<%#", T::Comment, R::Lines | R::Outright, "%>"}, {"<", "<%%", T::None},
            {"<", "<%[=-]?", T::Keyword, R::Lines | R::Outright, "%>", "ruby"}},
           {}, "rhtml");
    markup("vue", {}, {{"{", R"(\{\{)", T::Keyword, R::Lines, "}}", "typescript"}}, "");
    markup("svelte", {{"{", R"(\{(?:[#:/@]\w+(?: if)?)?)", T::Keyword, R::Lines | R::Pairs, "}", "typescript"}}, {},
           "");
    markup("astro", {{"{", R"(\{)", T::Keyword, R::Lines | R::Pairs, "}", "tsx"}},
           {{"-", R"(---\s*$)", T::Comment, R::Top | R::Alone, "---", "typescript"}}, "");
    // A PHP file is HTML until it says otherwise.
    const Rule variable{"$", R"(\$\w+)", T::Constant};
    markup("php", {{"<", R"(<\?(?:php\b|=|(?=\s)))", T::Keyword, R::Lines, "?>", "php-code"}}, {},
           "phtml php3 php4 php5 php7 php8 phps");
    all["php"].indent = "    ";
    Language php;
    php.rules = {{"/", R"(//(?:(?!\?>).)*)", T::Comment}, slashStar, {"#", R"(#(?!\[)(?:(?!\?>).)*)", T::Comment},
                 {"\"", "\"", T::String, R::Escapes | R::Lines, "\"", "php-text"}, longApostrophe,
                 {"`", "`", T::String, R::Escapes | R::Lines, "`", "php-text"},
                 {"<", R"(<<<[ \t]*'(\w+)')", T::String, R::Below | R::Alone | R::Shared, "\\1", "string"},
                 {"<", R"re(<<<[ \t]*"?(\w+)"?)re", T::String, R::Below | R::Alone | R::Shared, "\\1", "php-text"},
                 {"$", R"(\$this\b)", T::Constant},
                 {"$", R"(\$\w+(?=(?:\[[^\]]*\])*\s*(?:\?\?|[-+*/.%|&^])?=(?![=>])))", T::Key}, variable,
                 {"#", R"(#\[\w+)", T::Keyword}};
    php.marks = "_";
    php.capitals = true;
    php.keywords = split("abstract and as break callable case catch class clone const continue declare default do echo "
                         "else elseif empty enddeclare endfor endforeach endif endswitch endwhile enum exit extends "
                         "final finally fn for foreach function global goto if implements include include_once "
                         "instanceof insteadof interface isset list match namespace new or print private protected "
                         "public readonly require require_once return static switch throw trait try unset use var "
                         "while xor yield die");
    php.types = split("array bool float int iterable mixed never object string void");
    php.constants = split("true false null TRUE FALSE NULL self parent __DIR__ __FILE__ __LINE__ __CLASS__ "
                          "__FUNCTION__ __METHOD__ __NAMESPACE__");
    php.definers = split("function const");
    php.typers = split("class interface trait enum");
    php.colons = L::Hugged;
    php.comment = "//";
    insert("php-code", php);
    addInside("php-text", T::String,
              {{"{", R"(\{(?=\$))", T::Constant, R::Lines | R::Pairs, "}", "php-code"}, variable});
}

void Languages::addMarkdown() {
    // What can be anywhere in a line, also inside of each other. `**` and the
    // like open only if they close on the same line, since *.js never does.
    const QVector<Rule> spans{
        {"\\", R"(\\[!-/:-@\[-`{-~])", T::None},
        {"`", R"((`+)(?!`).+?(?<!`)\1(?!`))", T::String},
        {"<", "<!--", T::Comment, R::Lines, "-->"},
        {"<", R"(<(?:https?|ftp|mailto):[^>\s]*>)", T::String},
        {"!", R"(!(?=\[))", T::Key},
        {"[", R"(\[(?:[^\[\]]|\[[^\[\]]*\])*+\](?=\())", T::Key},
        {"(", R"re((?<=\])\((?:<[^>]*>|[^()\s]*(?:\([^()\s]*\)[^()\s]*)*)(?:\s+(?:"[^"]*"|'[^']*'))?\s*\))re",
         T::String},
        {"[", R"(\[\^[^\]\s]+\]:?|\[[^\[\]]+\]\[[^\[\]]*\])", T::Key},
        {"h", R"((?<![\w/])https?://[^\s<>()\[\]`"']+(?<![.,;:!?*_]))", T::String},
        {"*", R"(\*{3}(?=[^\s*])(?=.*?\S\*{3}))", T::Strong, 0, "***", "markdown-strong"},
        {"_", R"((?<!\w)_{3}(?=[^\s_])(?=.*?\S_{3}(?!\w)))", T::Strong, 0, "___", "markdown-strong"},
        {"*", R"(\*\*(?=[^\s*])(?=.*?[^\s*]\*\*))", T::Strong, 0, "**", "markdown-strong"},
        {"_", R"((?<!\w)__(?=[^\s_])(?=.*?[^\s_]__(?!\w)))", T::Strong, 0, "__", "markdown-strong"},
        {"*", R"(\*(?=[^\s*])(?=[^*]*[^\s*]\*(?!\*)))", T::Emphasis, 0, "*", "markdown-emphasis"},
        {"_", R"((?<![\w_])_(?=[^\s_])(?=[^_]*[^\s_]_(?!\w)))", T::Emphasis, 0, "_", "markdown-emphasis"},
        {"~", R"(~~(?=\S).+?(?<=\S)~~)", T::Comment},
        {"&", R"(&#?\w+;)", T::Constant},
        // With nothing to close them on the same line, only these two are
        // likely to go on: to the end of the paragraph at most.
        {"*", R"((?<![\w*])\*\*(?=[\w`"'(\[])(?!.*\*\*))", T::Strong, R::Paragraph, "**", "markdown-strong"},
        {"`", R"((?<!`)`(?=[^`\s][^`]*$))", T::String, R::Paragraph, "`", "markdown-code"}};
    // What starts a line starts something else, and so ends what's open.
    const Rule ending{"-*+>#|`~0-9", R"((?=[-*+>|]\s|#{1,6}\s|\d+[.)]\s|```|~~~))", T::None, R::First | R::Ends};
    // What only starts a line. A fence's language is \2, and its text is a
    // string when that's not one Plain knows.
    const QVector<Rule> lines{
        {"", R"((?:>[ \t]*)*(`{3,}(?=[^`]*$)|~{3,})[ \t]*\{?\.?([\w+#-]*).*)", T::Comment,
         R::First | R::Alone | R::Outright, "\\1", "\\2"},
        {"#", R"(#{1,6}(?:\s.*)?$)", T::Heading, R::First},
        {"=", R"(=+\s*$)", T::Heading, R::First},
        {"-*_", R"(([-*_])(?:[ \t]*\1){2,}\s*$)", T::Comment, R::First},
        {"|:-", R"(\|?[ \t]*:?-+:?[ \t]*(?:\|[ \t]*:?-+:?[ \t]*)+\|?\s*$)", T::Comment, R::First},
        {"-*+", R"([-*+](?=\s))", T::Keyword, R::First},
        {"0-9", R"(\d{1,9}[.)](?=\s))", T::Keyword, R::First},
        {"[", R"((?<=[-*+] )\[[ xX]\](?=\s))", T::Constant},
        {"[", R"(\[[^\]]+\]:(?=\s))", T::Key, R::First},
        {":", ":{3,}.*", T::Keyword, R::First}};
    const Rule quoted{">", ">", T::Comment, R::First, "", "markdown-quote"};
    // Pandoc's can end in ... too.
    const Rule frontMatter{"-", R"(---\s*$)", T::Comment, R::Top | R::Alone, "---\n...", "yaml"};
    const Rule plusMatter{"+", R"(\+\+\+\s*$)", T::Comment, R::Top | R::Alone, "+++", "toml"};
    const auto tags = [](const QString &language) {
        return QVector<Rule>{{"<", R"(</?[A-Za-z][\w:.-]*(?=[^<>]*>))", T::Keyword, 0, ">", language},
                             {"<", R"(</?[A-Za-z][\w:.-]*(?=\s|$))", T::Keyword, R::First | R::Lines, ">", language}};
    };
    addInside("markdown-code", T::String, {ending});
    addInside("markdown-strong", T::Strong, QVector<Rule>{ending} + spans);
    addInside("markdown-emphasis", T::Emphasis, spans);
    addInside("markdown-quote", T::Comment, lines + tags("html-tag") + spans);
    addInside("markdown", T::None,
              QVector<Rule>{frontMatter, plusMatter} + lines + QVector<Rule>{quoted} + tags("html-tag") + spans);
    // MDX is Markdown with JavaScript in it: tags with {...}, and blocks of
    // imports and exports up to a blank line.
    addInside("mdx", T::None,
              QVector<Rule>{frontMatter,
                            {"ie", R"((?=(?:import|export)\s))", T::None, R::First | R::Paragraph, "", "tsx"},
                            {"{", R"(\{)", T::Keyword, R::Lines | R::Pairs, "}", "tsx"}}
                  + lines + QVector<Rule>{quoted} + tags("tsx-tag") + spans);
    for (const char *name : {"markdown", "mdx", "markdown-quote"}) {
        all[name].lead = ">-*+";
        all[name].comment = "<!--";
        all[name].indent = "  ";
    }
    all["mdx"].comment = "{/*";
    call("markdown", "md mkd mkdn mdown qmd rmd livemd");
    call("mdx", "");
}

void Languages::addRest() {
    Language sql;
    sql.rules = {{"-", "--.*", T::Comment}, slashStar,
                 {"'", "'", T::String, R::Lines, "'"}, {"\"", "\"", T::String, 0, "\""}, {"`", "`[^`]*`", T::None},
                 {"$@", R"([$@]\w+)", T::Constant}};
    sql.marks = "_";
    sql.anyCase = true;
    sql.keywords = split("add after all alter analyze and as asc before begin between by cascade case cast check "
                         "collate column comment commit conflict constraint create cross cube current database declare "
                         "default deferrable delete desc distinct do drop each else elsif end escape except exclude "
                         "execute exists explain extension fetch filter first following for foreign from full function "
                         "generated grant group grouping having if ilike in index inner insert instead intersect into "
                         "is isnull join key language last lateral left like limit loop materialized merge natural no "
                         "not nothing notnull nulls of offset on only or order outer over partition perform plpgsql "
                         "policy pragma preceding primary privileges procedure raise range recursive references "
                         "refresh rename replace restrict return returning returns revoke right rollback rollup row "
                         "rows schema security select sequence set share similar stable table tablespace temp "
                         "temporary then to transaction trigger truncate unbounded union unique unlogged update using "
                         "vacuum values view volatile when where while window with without");
    sql.types = split("bigint bigserial bit blob boolean bool bytea char character cidr citext date datetime decimal "
                      "double float inet int int2 int4 int8 integer interval json jsonb mediumint mediumtext money "
                      "nchar ntext number numeric nvarchar oid precision real record serial smallint smallserial text "
                      "time timestamp timestamptz tinyint tinytext tsvector uuid varbinary varchar varchar2 varying "
                      "void year zone");
    sql.constants = split("null true false");
    sql.comment = "--";
    add("sql", sql, "psql pgsql mysql ddl dml plpgsql sqlite sqlite3 postgres postgresql");

    // What git and diff write. Added lines are the strings' color.
    addInside("diff", T::None,
              {{"d", "^diff .*", T::Heading}, {"I", "^Index: .*", T::Heading},
               {"+", R"(^\+\+\+ .*)", T::Key}, {"-", R"(^--- (?:"?[ab]/|/dev/null|.*\t).*)", T::Key},
               {"+", R"(^\+.*)", T::String}, {"-", "^--(?:-| ?)$", T::Comment}, {"-", "^-.*", T::Removed},
               {"@", "^@@.*?@@+", T::Keyword},
               {"inodrscBG\\=", R"(^(?:index |new file|deleted file|old mode|new mode|rename |copy |similarity |)"
                                R"(dissimilarity |Binary |GIT |\\|=+$).*)", T::Comment},
               {"A-Z", R"(^[A-Z][A-Za-z-]*:(?=\s))", T::Key}});
    call("diff", "patch");
    // A commit message's comments, and under its scissors, its diff.
    addInside("commit", T::None,
              {{"#", "^# -+ >8 -+$", T::Comment, R::Lines, "\n", "diff"}, {"#", "^#.*", T::Comment},
               {"A-Z", R"(^[A-Z][\w-]+(?=: ))", T::Key}, {"`", "`[^`]+`", T::String}});
    addInside("rebase", T::None,
              {{"#", "^#.*", T::Comment}, {"a-z", R"(^[a-z][a-z-]*(?=\s|$))", T::Keyword},
               {"0-9a-f", R"((?<=\s)[0-9a-f]{7,40}(?=\s|$))", T::Constant}});
    all["commit"].comment = all["rebase"].comment = "#";
    call("commit", "=commit_editmsg =merge_msg =tag_editmsg =squash_msg =notes_editmsg gitcommit");
    call("rebase", "=git-rebase-todo");

    const Rule dockerVariable{"$", R"(\$(?:\w+|\{[^}]*\}))", T::Constant};
    Language dockerfile;
    dockerfile.rules = {{"#", "#.*", T::Comment, R::First},
                        {"\"", "\"", T::String, R::Escapes | R::Carried, "\"", "dockerfile-text"},
                        {"'", R"((?<!\w)')", T::String, R::Escapes | R::Carried, "'"}, dockerVariable,
                        {"<", R"(<<-?["']?(\w+)["']?)", T::String, R::Below | R::Alone, "\\1", "string"},
                        {"A-Z", R"((?<!\S)[A-Z]{3,}(?=\s))", T::Keyword, R::First},
                        {"A", R"((?<=\s)AS(?=\s))", T::Keyword},
                        {"-", R"((?<!\S)--[\w-]+(?==))", T::Key}};
    dockerfile.equals = L::Argument;
    dockerfile.comment = "#";
    add("dockerfile", dockerfile, "docker containerfile =dockerfile =containerfile");
    addInside("dockerfile-text", T::String, {dockerVariable});

    const Rule makeVariable{"$", R"(\$(?:\((?:[^()]|\((?:[^()]|\([^()]*\))*\))*\)|\{[^}]*\}|\$?[\w@<^+?*%]))",
                            T::Constant};
    Language make;
    make.rules = {hash,
                  {"\\", R"(\\.)", T::None},
                  {"eo", R"((?:export|override)\s+(?=[\w.-]+\s*[:+?]*=))", T::Keyword, R::First | R::Names},
                  {"-a-z", R"(-?(?:s?include|ifn?eq|ifn?def|else|endif|define|endef|(?:un)?export|override|undefine|)"
                           R"(vpath)(?=\s|$|\())", T::Keyword, R::First},
                  {"", R"([\w.-]+(?=\s*(?:::?:?|[?+!])?=))", T::Key, R::First},
                  {"", R"(^[^\s#=:][^#=:]*(?=::?(?:[^=]|$)))", T::Key},
                  makeVariable,
                  {"\"", "\"", T::String, R::Escapes, "\"", "make-text"},
                  {"'", R"((?<!\w)')", T::String, 0, "'", "make-text"}};
    make.comment = "#";
    make.indent = "\t";
    add("make", make, "mk mak makefile just =makefile =gnumakefile =bsdmakefile =kbuild =justfile =.justfile");
    addInside("make-text", T::String, {makeVariable});

    const Rule cmakeVariable{"$", R"(\$(?:\w*\{(?:[^{}]|\$\w*\{[^{}]*\})*\}|<[\w:]+))", T::Constant};
    Language cmake;
    cmake.rules = {{"#", R"(#\[(=*)\[)", T::Comment, R::Lines, "]\\1]"}, hash,
                   {"[", R"((?<=[\s(])\[(=*)\[)", T::String, R::Lines, "]\\1]"},
                   {"\"", "\"", T::String, R::Escapes | R::Lines, "\"", "cmake-text"},
                   {"\\", R"(\\.)", T::None},
                   cmakeVariable,
                   {"a-zA-Z_", R"(\w+(?=\s*\())", T::Keyword, R::First}};
    cmake.keywords = split("NOT AND OR");
    cmake.constants = split("ON OFF TRUE FALSE");
    cmake.comment = "#";
    add("cmake", cmake, "=cmakelists.txt");
    addInside("cmake-text", T::String, {cmakeVariable});

    Language haskell;
    haskell.rules = {{"{", R"(\{-#.*?#-\})", T::Keyword}, {"{", R"(\{-)", T::Comment, R::Lines | R::Nests, "-}"},
                     {"-", R"(--+(?![!#$%&*+./<=>?@\\^|~:-]).*)", T::Comment}, quote,
                     {"'", R"((?<![\w'])'(?:[^'\\]|\\.[^']*)')", T::String},
                     {"a-z_", R"(^[a-z_][\w']*(?=\s*(?:,[\w', ]*)?::))", T::Key}};
    haskell.marks = "_'";
    haskell.capitals = true;
    haskell.keywords = split("case class data default deriving do else foreign forall if import in infix infixl infixr "
                             "instance let module newtype of then type where");
    haskell.contextual = split("as qualified hiding family pattern");
    haskell.constants = split("True False otherwise undefined");
    haskell.comment = "--";
    haskell.indent = "  ";
    add("haskell", haskell, "hs lhs runhaskell");

    const Rule elixirCode{"#", R"(#\{)", T::Keyword, R::Lines | R::Pairs, "}", "elixir"};
    Language elixir;
    elixir.rules = {hash,
                    {"\"", "\"\"\"", T::String, R::Escapes | R::Lines, "\"\"\"", "elixir-text"}, threeApostrophes,
                    {"~", R"(~[A-Za-z]\w*(?=["']))", T::String},
                    {"~", R"(~[a-z]([(\[{</|]))", T::String, R::Lines | R::Escapes, "\\1", "elixir-text"},
                    {"~", R"(~[A-Z]\w*([(\[{</|]))", T::String, R::Lines, "\\1"},
                    {"a-z", R"((?<=[)\]}])[a-z]{1,3}(?=[\s,)\]]|$))", T::String}, // ~w(a b)a
                    {"\"", "\"", T::String, R::Escapes | R::Lines, "\"", "elixir-text"}, apostrophe,
                    {":", R"((?<![:\w]):(?:[A-Za-z_][\w@]*[?!]?|"(?:[^"\\]|\\.)*+"))", T::Constant},
                    {"@", R"(@\w+)", T::Constant},
                    {"?", R"((?<!\w)\?(?:\\.|\S))", T::String}};
    elixir.marks = "_";
    elixir.tails = "?!";
    elixir.capitals = true;
    elixir.keywords = split("after alias and case catch cond def defp defmodule defmacro defmacrop defstruct "
                            "defprotocol defimpl defguard defguardp defdelegate defexception defoverridable do else "
                            "end fn for if import in not or quote raise receive require rescue reraise throw try "
                            "unless unquote use when with");
    elixir.constants = split("true false nil __MODULE__ __DIR__ __ENV__");
    elixir.definers = split("def defp defmacro defmacrop defguard defguardp defdelegate");
    elixir.typers = split("defmodule defprotocol defimpl");
    elixir.equals = L::Argument;
    elixir.colons = L::Hugged;
    elixir.notEquals = "=~>";
    elixir.comment = "#";
    elixir.indent = "  ";
    add("elixir", elixir, "ex exs iex");
    addInside("elixir-text", T::String, {elixirCode});

    Language r;
    r.rules = {hash, longQuote, longApostrophe, {"`", "`[^`]*`", T::None},
               {"a-zA-Z.", R"((?<![\w.$@])[\w.]+(?=\s*<<?-))", T::Key}, {"%", "%[^%\\s]*%", T::Keyword}};
    r.marks = "_.";
    r.keywords = split("if else repeat while function for next break in library require");
    r.constants = split("TRUE FALSE NULL NA NaN Inf NA_integer_ NA_real_ NA_character_");
    r.equals = L::Listed;
    r.comment = "#";
    r.indent = "  ";
    add("r", r, "rscript");

    Language julia;
    julia.rules = {{"#", "#=", T::Comment, R::Lines | R::Nests, "=#"}, hash,
                   {"r", R"re((?<!\w)raw("""|"))re", T::String, R::Lines, "\\1"}, threeQuotes, longQuote,
                   {"`", "`", T::String, R::Lines | R::Escapes, "`"},
                   {"'", R"((?<![\w)\]}'.])'(?:[^'\\]|\\.[^']*)')", T::String},
                   {":", R"((?<![:\w)\]"]):[A-Za-z_]\w*)", T::Constant},
                   {"@", R"(@[\w.]+)", T::Keyword}};
    julia.marks = "_!";
    julia.capitals = true;
    julia.keywords = split("abstract baremodule begin break catch const continue do else elseif end export finally for "
                           "function global if import in isa let local macro module mutable outer primitive quote "
                           "return struct try type using where while");
    julia.contextual = split("public");
    julia.constants = split("true false nothing missing");
    julia.definers = split("function macro const");
    julia.typers = split("struct module");
    julia.equals = L::Listed;
    julia.notEquals = "=>";
    julia.comment = "#";
    add("julia", julia, "jl");

    // Every Lisp: what's called is the first word after a (.
    Language lisp;
    lisp.rules = {{";", ";.*", T::Comment}, {"#", R"(#\|)", T::Comment, R::Lines | R::Nests, "|#"},
                  {"#", "#_", T::Comment},
                  longQuote, {"\\#", R"(#?\\(?:\w+|.))", T::String}, {"?", R"((?<=[\s(])\?\\?.(?=[\s)]))", T::String},
                  {":", R"((?<![\w:]):[\w.*+!?<>=/:-]+)", T::Constant},
                  {"#", R"(#(?:true|false|t|f|nil)(?!\w))", T::Constant}};
    lisp.marks = "_-*+!?<>=/.&%$";
    lisp.keywords = split("and begin case catch cond condp condition-case declare def define define-derived-mode "
                          "define-minor-mode define-module define-record-type define-syntax defadvice defcustom "
                          "defface defgroup defmacro defmethod defmulti defn defn- defonce defparameter defprotocol "
                          "defrecord defstruct deftest deftype defun defvar defvar-local do doseq dolist dotimes else "
                          "export fn for if if-let if-not import in-ns interactive is lambda let let* let-values "
                          "letrec library loop module not ns or progn provide quote recur require save-excursion set! "
                          "setf setq setq-local testing throw try unless unwind-protect use use-modules when when-let "
                          "when-not while with-current-buffer");
    lisp.constants = split("t nil true false");
    lisp.definers = split("def define defcustom defface defgroup defmacro defmethod defmulti defn defn- defonce "
                          "defparameter defprotocol defrecord defstruct deftest deftype defun defvar defvar-local "
                          "define-derived-mode define-minor-mode ns");
    lisp.starts = "(";
    lisp.lead = "(";
    lisp.comment = ";";
    lisp.indent = "  ";
    add("lisp", lisp,
        "el clj cljs cljc edn scm ss sld rkt lsp cl fnl clojure scheme elisp emacs-lisp racket guile sbcl bb =.emacs");

    Language tex;
    tex.rules = {{"\\", R"(\\(?:[A-Za-z@]+\*?|.))", T::Keyword}, {"%", "%.*", T::Comment},
                 {"$", R"(\$\$?[^$]+\$\$?)", T::String}, {"{", R"((?<=\\begin|\\end)\{[^}]*\})", T::Type}};
    tex.words = false;
    tex.comment = "%";
    tex.indent = "  ";
    add("tex", tex, "sty cls ltx latex");
}

const Language &Language::named(const QString &name) {
    const Languages &languages = Languages::known();
    const auto language = languages.all.constFind(name);
    if (language != languages.all.constEnd())
        return *language;
    return *languages.all.constFind(languages.files.value(name.toLower(), "text"));
}

bool Language::isKnown(const QString &name) {
    return Languages::known().files.contains(name.toLower());
}

QStringList Language::names() {
    return Languages::known().all.keys();
}

QString Language::of(const QString &path, const QString &firstLine) {
    const QHash<QString, QString> &files = Languages::known().files;
    // A copy or a template is in the language of what it's a copy of.
    static const QSet<QString> copies = split("in bak backup old orig new save sample example default dist template "
                                              "tmpl tpl local disabled pacnew pacsave rpmnew rpmsave dpkg-old "
                                              "dpkg-dist");
    static const QRegularExpression digits("^[0-9-]+$");
    QString name = QFileInfo(path).fileName().toLower();
    if (name.startsWith(".env."))
        return "conf";
    for (const char *kind : {"dockerfile", "containerfile", "makefile"})
        if (name.startsWith(QLatin1String(kind) + '.') && !files.contains(name.mid(name.lastIndexOf('.') + 1)))
            return files.value(QLatin1Char('=') + QLatin1String(kind));
    QString language;
    while (language.isEmpty()) {
        language = files.value('=' + name);
        const qsizetype dot = name.lastIndexOf('.');
        if (!language.isEmpty() || dot < 0)
            break;
        const QString suffix = name.mid(dot + 1);
        language = files.value(suffix);
        if (!copies.contains(suffix) && !digits.match(suffix).hasMatch())
            break;
        name.truncate(dot);
    }
    // XML says what it is, whatever it's called: fontconfig's fonts.conf, or
    // Qt's translations, which are .ts.
    if (firstLine.startsWith("<?xml") && language != "html" && language != "erb" && language != "php")
        return "xml";
    // Waybar's config can have no extension, and is JSON all the same.
    if (name == "config" && (firstLine.startsWith('{') || firstLine.startsWith("//")))
        return "jsonc";
    if (!language.isEmpty())
        return language;

    // The program a script is for: python3 in #!/usr/bin/env -S python3 -u.
    if (firstLine.startsWith("#!")) {
        for (const QString &part : firstLine.mid(2).split(u' ', Qt::SkipEmptyParts)) {
            static const QRegularExpression version("[0-9.]+$");
            const QString program = part.mid(part.lastIndexOf('/') + 1).remove(version);
            if (program == "env" || program.startsWith('-') || program.contains('='))
                continue;
            return files.value(program, "text");
        }
    }
    // grub, sshd_config, pam.d/login: what else there has no extension.
    return path.startsWith("/etc/") && !name.contains('.') ? "conf" : "text";
}
