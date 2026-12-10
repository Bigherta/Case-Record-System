#include "parser.hpp"
#include "Token.hpp"
#include "archive.hpp"
#include "case.hpp"
#include "validator.hpp"
#include <cctype>
#include <charconv>
#include <istream>
#include <ostream>

namespace archive
{
namespace
{
[[noreturn]] void invalid() { throw Failure(400, "invalid command"); }

// The original grammar splits on spaces outside double quotes, and treats
// tabs and unmatched quotes as errors. Keep the quotes for field validation.
TokenStream tokenize(const std::string &line)
{
    std::vector<Token> tokens;
    size_t pos = 0;
    while (pos < line.size())
    {
        if (line[pos] == ' ')
        {
            ++pos;
            continue;
        }
        size_t start = pos;
        bool quoted = false;
        while (pos < line.size())
        {
            char ch = line[pos];
            if (!quoted && ch == ' ')
                break;
            if (ch != ' ' && std::isspace(static_cast<unsigned char>(ch)))
                invalid();
            if (ch == '"')
                quoted = !quoted;
            ++pos;
        }
        if (quoted)
            invalid();
        auto text = line.substr(start, pos - start);
        tokens.push_back({matchTokenType(text), std::move(text), static_cast<int>(start)});
    }
    return TokenStream(std::move(tokens));
}
std::string word(TokenStream &tokens)
{
    auto token = tokens.get();
    if (!token)
        invalid();
    return token->text;
}
void end(const TokenStream &tokens)
{
    if (tokens.peek())
        invalid();
}
std::pair<std::string, Json> field(const std::string &token)
{
    auto eq = token.find('=');
    if (!token.starts_with('-') || eq == std::string::npos || eq < 2)
        invalid();
    auto key = token.substr(1, eq - 1), value = token.substr(eq + 1);
    bool quoted = value.size() >= 2 && value.front() == '"' && value.back() == '"';
    if (quoted)
        value = value.substr(1, value.size() - 2);
    if ((key == "third_party" || key == "assign_date" || key == "judge_date") &&
        ((!quoted && value == "null") || (quoted && key == "third_party" && value.empty())))
        return {key, nullptr};
    if (value.empty())
        invalid();
    if (key == "name" || key == "client" || key == "counterpart" || key == "third_party" || key == "timenode")
    {
        if (!quoted)
            invalid();
        return {key, value};
    }
    if (quoted)
        invalid();
    if (key == "closed" || key == "is_closed")
    {
        expect(value).toBeOneOf("0", "1");
        return {"is_closed", value == "1"};
    }
    if (key != "case_id" && key != "assign_date" && key != "judge_date")
        invalid();
    return {key, value};
}
std::string days(const std::string &text)
{
    int n = 0;
    auto r = std::from_chars(text.data(), text.data() + text.size(), n);
    if (r.ec != std::errc{} || r.ptr != text.data() + text.size() || n < 0 || text != std::to_string(n))
        invalid();
    return text;
}
Date display_date(const Json &value)
{
    if (value.is_null())
        return Date();
    const auto &iso = value.get_ref<const std::string &>();
    return Date(std::stoi(iso.substr(0, 4)), std::stoi(iso.substr(5, 2)), std::stoi(iso.substr(8)));
}
void show(Archive &db, const std::string &token, TokenStream &tokens, std::ostream &out)
{
    Json args = Json::object();
    if (tokens.peek())
    {
        auto arg = word(tokens);
        if (!arg.starts_with('-'))
            args["dis_time"] = days(arg);
        else
        {
            auto [key, value] = field(arg);
            if (key != "name" && key != "case_id")
                invalid();
            args[key] = value;
            if (tokens.peek())
            {
                auto window = days(word(tokens));
                // The original exact-number lookup ignores a valid time window.
                if (key == "name")
                    args["dis_time"] = window;
            }
        }
        end(tokens);
    }
    auto rows = db.call(token, "show", args).at("cases");
    if (rows.empty())
        out << '\n';
    for (const auto &c : rows)
    {
        Case printable(c.at("case_id").get<std::string>());
        printable.set_client(c.at("client"));
        printable.set_counterpart(c.at("counterpart"));
        if (!c.at("third_party").is_null())
            printable.set_third_party(c.at("third_party"));
        printable.set_assign_date(display_date(c.at("assign_date")));
        printable.set_judge_date(display_date(c.at("judge_date")));
        printable.set_timenode(c.at("timenode"));
        printable.set_is_closed(c.at("is_closed"));
        out << printable;
    }
}
} // namespace

void run_cli(Archive &db, std::istream &input, std::ostream &out)
{
    struct Frame
    {
        std::string token;
        Json selection;
    };
    std::vector<Frame> stack;
    for (std::string line; std::getline(input, line);)
    {
        try
        {
            if (!line.empty() && line.back() == '\r')
                line.pop_back();
            auto tokens = tokenize(line);
            auto cmd = tokens.get();
            if (!cmd)
                continue;
            if (cmd->type == EXIT)
            {
                end(tokens);
                break;
            }
            if (cmd->type == LOGIN)
            {
                auto id = word(tokens), pass = word(tokens);
                end(tokens);
                stack.push_back({db.login(id, pass).token, nullptr});
                continue;
            }
            if (stack.empty())
                invalid();
            auto &current = stack.back();
            if (cmd->type == LOGOUT)
            {
                end(tokens);
                try
                {
                    db.call(current.token, "session");
                }
                catch (const Failure &e)
                {
                    if (e.status == 401)
                    {
                        db.logout(current.token);
                        stack.pop_back();
                    }
                    throw;
                }
                db.logout(current.token);
                stack.pop_back();
            }
            else if (cmd->type == SELECT)
            {
                auto id = word(tokens);
                end(tokens);
                current.selection = db.call(current.token, "select", {{"case_id", id}});
            }
            else if (cmd->type == MODIFY)
            {
                if (current.selection.is_null())
                    invalid();
                Json args = {{"uid", current.selection.at("uid")},
                             {"version", current.selection.at("version")}};
                do
                {
                    auto [key, value] = field(word(tokens));
                    if (key == "name" || args.contains(key))
                        invalid();
                    args[key] = std::move(value);
                } while (tokens.peek());
                current.selection = db.call(current.token, "update", args);
            }
            else if (cmd->type == SHOW)
                show(db, current.token, tokens, out);
            else if (cmd->type == PASSWD)
            {
                auto user = word(tokens), second = word(tokens);
                if (tokens.peek())
                {
                    auto pass = word(tokens);
                    end(tokens);
                    db.call(current.token, "passwd",
                            {{"user", user}, {"old_password", second}, {"new_password", pass}});
                }
                else
                    db.call(current.token, "adminpasswd", {{"user", user}, {"new_password", second}});
            }
            else if (cmd->text == "snapshot")
            {
                auto action = word(tokens), id = word(tokens);
                end(tokens);
                db.call(current.token, "snapshot", {{"action", action}, {"id", id}});
                if (action == "restore" || action == "merge")
                    stack.clear();
            }
            else if (cmd->text == "useradd")
            {
                auto user = word(tokens), pass = word(tokens), level = word(tokens);
                end(tokens);
                expect(level).toBeOneOf("1", "7");
                db.call(current.token, "useradd",
                        {{"user", user}, {"password", pass}, {"level", level[0] - '0'}});
            }
            else if (cmd->text == "userdel")
            {
                auto user = word(tokens);
                end(tokens);
                db.call(current.token, "userdel", {{"user", user}});
            }
            else if (cmd->text == "case" && word(tokens) == "delete")
            {
                end(tokens);
                if (current.selection.is_null())
                    invalid();
                db.call(current.token, "delete", current.selection);
                current.selection = nullptr;
            }
            else
                invalid();
        }
        catch (const std::exception &)
        {
            out << "Invalid\n";
        }
    }
}
} // namespace archive
