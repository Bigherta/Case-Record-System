#include "../include/parser.hpp"
#include <cctype>
#include <ctime>
#include <iostream>
#include <string>
#include "../include/user.hpp"

// 将字符串匹配成对应的枚举类
TokenType Parser::matchkeyword(const std::string &text) const { return matchTokenType(text); }

// 解析一行源码，将输入行分割成tokens
TokenStream Parser::tokenize(const std::string &line, bool &is_valid) const
{
    std::vector<Token> tokens;
    std::size_t column = 0;
    while (column < line.size())
    {
        char ch = line[column];

        // 只允许空白符为空格；多个连续空格等价
        if (std::isspace(static_cast<unsigned char>(ch)))
        {
            if (ch != ' ')
                is_valid = false;
            ++column;
            continue;
        }

        // 提取一个 token：空格分隔，但允许在双引号内包含空格
        const std::size_t start = column;
        bool in_quotes = false;
        std::string text;
        while (column < line.size())
        {
            const char cur = line[column];

            if (cur == '"')
            {
                in_quotes = !in_quotes;
                text.push_back(cur);
                ++column;
                continue;
            }

            if (!in_quotes && cur == ' ')
                break;

            if (std::isspace(static_cast<unsigned char>(cur)) && cur != ' ')
                is_valid = false;

            text.push_back(cur);
            ++column;
        }
        if (in_quotes)
            is_valid = false; // 引号未闭合

        TokenType type = matchkeyword(text);
        if (type == BLANK)
            type = TEXT;
        tokens.push_back(Token{type, text, static_cast<int>(start)});
    }
    return TokenStream(std::move(tokens));
}

bool Parser::isLetterChar(char ch) noexcept { return std::isalpha(static_cast<unsigned char>(ch)); }

bool Parser::isNumberChar(char ch) noexcept
{
    return (std::isalnum(static_cast<unsigned char>(ch)) && !std::isalpha(static_cast<unsigned char>(ch)));
}

// 检查字符串是否为有效的整数（不超过int范围）
bool Parser::isN(std::string str) noexcept
{
    if (str.empty() || str.size() > 10)
        return false;
    if (str == "0")
        return true;
    if (str[0] < '1' || str[0] > '9')
        return false;
    for (char c: str)
    {
        if (!std::isdigit(static_cast<unsigned char>(c)))
        {
            return false;
        }
    }
    if (str.size() == 10 && str > "2147483647")
        return false;
    return true;
}

// 检查字符串是否为有效的浮点数
bool Parser::isD(std::string str) noexcept
{
    if (str.empty() || str.size() > 13)
        return false;
    if (str == "0")
        return true;
    if (str[0] == '0')
    {
        if (str.size() == 1)
            return false;
        if (str[1] != '.')
            return false;
    }
    std::size_t dot_pos = std::string::npos;
    for (std::size_t i = 0; i < str.size(); ++i)
    {
        if (!std::isdigit(static_cast<unsigned char>(str[i])) && str[i] != '.')
            return false;
        if (str[i] == '.')
        {
            if (i == 0 || i + 1 == str.size())
                return false;
            if (dot_pos != std::string::npos)
                return false;
            dot_pos = i;
        }
    }
    return true;
}

// 执行指令的主函数
void Parser::execute(const std::string &line_raw, UserManager &userManager, bool &is_running)
{
    auto is_valid_visible_ascii_no_quote = [](const std::string &s, std::size_t max_len) -> bool {
        if (s.empty() || s.size() > max_len)
            return false;
        for (unsigned char ch: s)
        {
            if (ch < 33 || ch > 126)
                return false;
            if (ch == '"')
                return false;
        }
        return true;
    };

    auto utf8_char_len = [](unsigned char ch) -> int {
        if ((ch & 0b10000000) == 0)
            return 1;
        else if ((ch & 0b11100000) == 0b11000000)
            return 2;
        else if ((ch & 0b11110000) == 0b11100000)
            return 3;
        else if ((ch & 0b11111000) == 0b11110000)
            return 4;
        else
            return -1;
    };
    auto is_hanzi = [](int code) -> bool {
        return (code >= 0x4E00 && code <= 0x9FFF) || (code >= 0x3400 && code <= 0x4DBF) ||
               (code >= 0x20000 && code <= 0x2A6DF) || (code >= 0x2A700 && code <= 0x2B73F) ||
               (code >= 0x2B740 && code <= 0x2B81F) || (code >= 0x2B820 && code <= 0x2CEAF) ||
               (code >= 0x2CEB0 && code <= 0x2EBEF) || (code >= 0x30000 && code <= 0x3134F) ||
               (code >= 0x31350 && code <= 0x323AF);
    };
    auto is_special = [](int code_point) -> bool {
        return code_point == 0x00B7 || code_point == 0x2014 || code_point == 0xFF08 || code_point == 0xFF09 ||
               code_point == 0xFF1A;
    };
    auto is_chinese_valid = [&](const std::string &str, std::size_t max_chars) -> bool {
        if (str.empty())
            return false;
        if (str.size() > max_chars * 4)
            return false;
        std::size_t column = 0;
        std::size_t count = 0;
        while (column < str.size())
        {
            int char_len = utf8_char_len(static_cast<unsigned char>(str[column]));
            int code_point;
            switch (char_len)
            {
                case 1: {
                    code_point = static_cast<unsigned char>(str[column]);
                    if (code_point < 0x0021 || code_point > 0x007E || code_point == 0x0022)
                        return false;
                    column++;
                    break;
                }
                case 2: {
                    if (column + 1 >= str.size())
                        return false;
                    unsigned char ch1 = static_cast<unsigned char>(str[column]);
                    unsigned char ch2 = static_cast<unsigned char>(str[column + 1]);
                    if (ch1 < 0xC2 || ch1 > 0xDF)
                        return false;
                    if ((ch2 & 0b11000000) != 0b10000000)
                        return false;
                    int x = ch1 & 0b00011111;
                    int y = ch2 & 0b00111111;
                    code_point = x * 64 + y;
                    if (code_point < 0x80)
                        return false;
                    if (!is_special(code_point))
                        return false;
                    column += 2;
                    break;
                }
                case 3: {
                    if (column + 2 >= str.size())
                        return false;
                    unsigned char ch1 = static_cast<unsigned char>(str[column]);
                    if (ch1 < 0xE0 || ch1 > 0xEF)
                        return false;
                    unsigned char ch2 = static_cast<unsigned char>(str[column + 1]);
                    if ((ch2 & 0b11000000) != 0b10000000)
                        return false;
                    unsigned char ch3 = static_cast<unsigned char>(str[column + 2]);
                    if ((ch3 & 0b11000000) != 0b10000000)
                        return false;
                    int x = ch1 & 0b00001111;
                    int y = ch2 & 0b00111111;
                    int z = ch3 & 0b00111111;
                    code_point = x * 4096 + y * 64 + z;
                    if (code_point < 0x800)
                        return false;
                    if (!is_hanzi(code_point) && !is_special(code_point))
                        return false;
                    column += 3;
                    break;
                }
                case 4: {
                    if (column + 3 >= str.size())
                        return false;
                    unsigned char ch1 = static_cast<unsigned char>(str[column]);
                    if (ch1 < 0xF0 || ch1 > 0xF4)
                        return false;
                    unsigned char ch2 = static_cast<unsigned char>(str[column + 1]);
                    if ((ch2 & 0b11000000) != 0b10000000)
                        return false;
                    unsigned char ch3 = static_cast<unsigned char>(str[column + 2]);
                    if ((ch3 & 0b11000000) != 0b10000000)
                        return false;
                    unsigned char ch4 = static_cast<unsigned char>(str[column + 3]);
                    if ((ch4 & 0b11000000) != 0b10000000)
                        return false;
                    int x = ch1 & 0b00000111;
                    int y = ch2 & 0b00111111;
                    int z = ch3 & 0b00111111;
                    int w = ch4 & 0b00111111;
                    code_point = x * 262144 + y * 4096 + z * 64 + w;
                    if (code_point < 0x10000 || code_point > 0x10FFFF)
                        return false;
                    if (!is_hanzi(code_point))
                        return false;
                    column += 4;
                    break;
                }
                default:
                    return false;
            }
            ++count;
            if (count > max_chars)
                return false;
        }
        return true;
    };

    std::string line = line_raw;
    if (line.empty())
        return;
    while (!line.empty() && (line.back() == '\r' || line.back() == '\n'))
        line.pop_back();

    bool is_valid = true;
    TokenStream tokens_ = tokenize(line, is_valid);
    if (!is_valid)
    {
        std::cout << "Invalid\n";
        return;
    }
    if (tokens_.size() == 0)
        return;
    const TokenType cmd = tokens_.get()->type;
    switch (cmd)
    {
        case LOGIN: {
            // su [User-ID] [Password]
            if (tokens_.size() != 3)
            {
                std::cout << "Invalid\n";
                break;
            }
            const std::string userID_ = tokens_.get()->text;
            const std::string password_ = tokens_.get()->text;
            if (!userManager.login(userID_, password_))
            {
                std::cout << "Invalid\n";
            }
            break;
        }
        case LOGOUT: {
            if (tokens_.size() != 1)
            {
                std::cout << "Invalid\n";
                break;
            }
            if (!userManager.logout())
            {
                std::cout << "Invalid\n";
                break;
            }
            break;
        }
        case PASSWD: {
            // passwd [User-ID] [Current-Password] [New-Password]
            // passwd [User-ID] [New-Password]    （管理员可不提供旧密码）
            if (userManager.getCurrentUser().privilegeLevel < 1)
            {
                std::cout << "Invalid\n";
                break;
            }
            if (tokens_.size() != 3 && tokens_.size() != 4)
            {
                std::cout << "Invalid\n";
                break;
            }
            const std::string userID_ = tokens_.get()->text;
            std::string cur_Password_;
            std::string new_Password_;
            if (tokens_.size() == 4)
            {
                cur_Password_ = tokens_.get()->text;
                new_Password_ = tokens_.get()->text;
            }
            else
            {
                new_Password_ = tokens_.get()->text;
            }

            if (!userManager.passwd(userID_, cur_Password_, new_Password_))
            {
                std::cout << "Invalid\n";
                break;
            }
            break;
        }

        case SHOW: {
            // show
            // show [N]               -> 仅显示最近 N 天内结案(判决)的案件
            // show -case_id=[ID]
            // show -name="[Name]" ([dis_time])?
            if (userManager.getCurrentUser().privilegeLevel < 1)
            {
                std::cout << "Invalid\n";
                break;
            }

            if (tokens_.size() == 1)
            {
                storage<IdTag> st("case_id");
                st.Show();
                break;
            }

            if (tokens_.size() != 2 && tokens_.size() != 3)
            {
                std::cout << "Invalid\n";
                break;
            }

            const std::string arg = tokens_.get()->text;
            int dis_time = INT_MAX;
            if (tokens_.size() == 3)
            {
                const std::string dis_arg = tokens_.get()->text;
                if (!Parser::isN(dis_arg))
                {
                    std::cout << "Invalid\n";
                    break;
                }
                long long dis = std::stoll(dis_arg);
                if (dis < 0 || dis > INT_MAX)
                {
                    std::cout << "Invalid\n";
                    break;
                }
                dis_time = static_cast<int>(dis);
            }

            // show [dis_time] 仅允许一个参数
            if (Parser::isN(arg))
            {
                if (tokens_.size() != 2)
                {
                    std::cout << "Invalid\n";
                    break;
                }
                long long dis = std::stoll(arg);
                if (dis < 0 || dis > INT_MAX)
                {
                    std::cout << "Invalid\n";
                    break;
                }
                storage<IdTag> st("case_id");
                st.Show(static_cast<int>(dis));
                break;
            }

            // show -case_id=... 或 show -name="..." ([dis_time])?
            if (arg.empty() || arg[0] != '-')
            {
                std::cout << "Invalid\n";
                break;
            }
            std::size_t eq = arg.find('=');
            if (eq == std::string::npos || eq <= 1)
            {
                std::cout << "Invalid\n";
                break;
            }

            const std::string key = arg.substr(1, eq - 1);
            std::string raw_value = arg.substr(eq + 1);
            const bool quoted = (raw_value.size() >= 2 && raw_value.front() == '"' && raw_value.back() == '"');
            std::string value = raw_value;
            if (quoted)
                value = raw_value.substr(1, raw_value.size() - 2);

            // 标准要求：show -name 必须使用双引号包裹
            if (key == "name" && !quoted)
            {
                std::cout << "Invalid\n";
                break;
            }
            // 标准要求：show -case_id 不使用双引号（严格匹配文法）
            if (key == "case_id" && quoted)
            {
                std::cout << "Invalid\n";
                break;
            }

            if (key == "name")
            {
                if (!is_chinese_valid(value, 60))
                {
                    std::cout << "Invalid\n";
                    break;
                }
                std::vector<Case> all;
                storage<ClientTag> a(value);
                storage<CounterTag> b(value);
                storage<ThirdPartyTag> c(value);
                a.Collect(all, dis_time);
                b.Collect(all, dis_time);
                c.Collect(all, dis_time);

                if (all.empty())
                {
                    std::cout << "\n";
                    break;
                }
                std::sort(all.begin(), all.end());
                all.erase(std::unique(all.begin(), all.end()), all.end());
                for (auto &cs: all)
                    std::cout << cs;
                break;
            }

            // 仅允许 -case_id 与 -name
            if (key == "case_id")
            {
                if (!is_valid_visible_ascii_no_quote(value, 60))
                {
                    std::cout << "Invalid\n";
                    break;
                }
                storage<IdTag> st("case_id");
                st.SearchId(value);
                break;
            }
            std::cout << "Invalid\n";
            break;
        }
        case SELECT: {
            // select [case_id]
            if (userManager.getCurrentUser().privilegeLevel < 1 || tokens_.size() != 2)
            {
                std::cout << "Invalid\n";
                break;
            }
            const std::string case_id = tokens_.get()->text;
            if (!is_valid_visible_ascii_no_quote(case_id, 60))
            {
                std::cout << "Invalid\n";
                break;
            }
            storage<IdTag> st("case_id");
            if (!st.Find(case_id))
            {
                st.Insert(Case(case_id));
            }
            userManager.getSelectedCaseId() = case_id;
            break;
        }
        case MODIFY: {
            // modify -field=value ... （必须先 select 一个 case）
            if (userManager.getCurrentUser().privilegeLevel < 1 || !userManager.is_valid_to_getSelectedCaseId() ||
                userManager.getSelectedCaseId().empty() || tokens_.size() < 2)
            {
                std::cout << "Invalid\n";
                break;
            }

            std::string case_id_;
            std::string client_;
            std::string counterpart_;
            std::string third_party_;
            std::string assign_date_;
            std::string judge_date_;
            std::string timenode_;
            std::string is_closed_;

            bool seen_case_id = false;
            bool seen_client = false;
            bool seen_counterpart = false;
            bool seen_third_party = false;
            bool seen_assign_date = false;
            bool seen_judge_date = false;
            bool seen_timenode = false;
            bool seen_is_closed = false;

            bool ok = true;
            while (tokens_.peek() != nullptr)
            {
                const std::string text_ = tokens_.get()->text;
                if (text_.empty() || text_[0] != '-')
                {
                    ok = false;
                    break;
                }
                std::size_t eq = text_.find('=');
                if (eq == std::string::npos || eq <= 1)
                {
                    ok = false;
                    break;
                }
                const std::string key = text_.substr(1, eq - 1);
                std::string raw_value = text_.substr(eq + 1);
                const bool quoted = (raw_value.size() >= 2 && raw_value.front() == '"' && raw_value.back() == '"');
                std::string value = raw_value;
                if (quoted)
                    value = raw_value.substr(1, raw_value.size() - 2);

                // 标准要求：字段值不能为空
                if (value.empty())
                {
                    ok = false;
                    break;
                }

                const TokenType field = matchkeyword(key);
                switch (field)
                {
                    case CASE_ID:
                        if (seen_case_id)
                        {
                            ok = false;
                            break;
                        }
                        seen_case_id = true;
                        // 标准要求：-case_id 不使用双引号
                        if (quoted)
                        {
                            ok = false;
                            break;
                        }
                        case_id_ = value;
                        break;
                    case CLIENT:
                        if (seen_client)
                        {
                            ok = false;
                            break;
                        }
                        seen_client = true;
                        // 标准要求：-client 必须使用双引号包裹
                        if (!quoted)
                        {
                            ok = false;
                            break;
                        }
                        client_ = value;
                        break;
                    case COUNTERPART:
                        if (seen_counterpart)
                        {
                            ok = false;
                            break;
                        }
                        seen_counterpart = true;
                        if (!quoted)
                        {
                            ok = false;
                            break;
                        }
                        counterpart_ = value;
                        break;
                    case THIRD_PARTY:
                        if (seen_third_party)
                        {
                            ok = false;
                            break;
                        }
                        seen_third_party = true;
                        if (!quoted)
                        {
                            ok = false;
                            break;
                        }
                        third_party_ = value;
                        break;
                    case ASSIGN_DATE:
                        if (seen_assign_date)
                        {
                            ok = false;
                            break;
                        }
                        seen_assign_date = true;
                        // 日期按标准为 yyyy-m-d / yyyy-mm-dd，不加引号
                        if (quoted)
                        {
                            ok = false;
                            break;
                        }
                        assign_date_ = value;
                        break;
                    case JUDGE_DATE:
                        if (seen_judge_date)
                        {
                            ok = false;
                            break;
                        }
                        seen_judge_date = true;
                        if (quoted)
                        {
                            ok = false;
                            break;
                        }
                        judge_date_ = value;
                        break;
                    case TIMENODE:
                        if (seen_timenode)
                        {
                            ok = false;
                            break;
                        }
                        seen_timenode = true;
                        if (!quoted)
                        {
                            ok = false;
                            break;
                        }
                        timenode_ = value;
                        break;
                    case IS_CLOSED:
                        if (seen_is_closed)
                        {
                            ok = false;
                            break;
                        }
                        seen_is_closed = true;
                        // 0/1 不加引号
                        if (quoted)
                        {
                            ok = false;
                            break;
                        }
                        is_closed_ = value;
                        break;
                    default:
                        ok = false;
                        break;
                }
                if (!ok)
                    break;
            }

            if (!ok)
            {
                std::cout << "Invalid\n";
                break;
            }

            const std::string selected = userManager.getSelectedCaseId();
            if (!storage<IdTag>::modify_case(case_id_, client_, counterpart_, third_party_, assign_date_, judge_date_,
                                             timenode_, is_closed_, selected))
            {
                std::cout << "Invalid\n";
                break;
            }

            if (!case_id_.empty())
                userManager.getSelectedCaseId() = case_id_;
            break;
        }
        case EXIT: {
            if (tokens_.size() != 1)
            {
                std::cout << "Invalid\n";
                break;
            }
            userManager.exit();
            is_running = false;
            return;
        }
        case TEXT:
            std::cout << "Invalid\n";
            break;
        default:
            break;
    }
}
