#include "../include/Token.hpp"
#include <memory>
#include <unordered_map>

TokenType matchTokenType(const std::string &text)
{
    static const std::unordered_map<std::string, TokenType> kTable = {
            {"su", LOGIN},
            {"logout", LOGOUT},
            {"passwd", PASSWD},
            {"quit", EXIT},
            {"exit", EXIT},

          

            {"show", SHOW},
           
            {"select", SELECT},
            {"modify", MODIFY},


            // 卷宗字段（与 Case/date 对齐）
            {"case_id", CASE_ID},
            {"client", CLIENT},
            {"counterpart", COUNTERPART},
            {"third_party", THIRD_PARTY},
            {"assign_date", ASSIGN_DATE},
            {"judge_date", JUDGE_DATE},
            {"timenode", TIMENODE},
            {"is_closed", IS_CLOSED},
            {"closed", IS_CLOSED},
    };

    auto it = kTable.find(text);
    if (it != kTable.end())
    {
        return it->second;
    }
    return BLANK;
}

TokenStream::TokenStream(std::vector<Token> &&tokens) : tokens_(std::move(tokens)), cursor_(0) {}

const std::shared_ptr<Token> TokenStream::peek() const
{
    if (cursor_ >= static_cast<int>(tokens_.size()))
    {
        return nullptr;
    }
    std::shared_ptr<Token> temp = std::make_shared<Token>(tokens_[cursor_]);
    return temp;
} // 查看当前token并返回指针

const std::shared_ptr<Token> TokenStream::get()
{
    const std::shared_ptr<Token> current = peek();
    if (current != nullptr)
    {
        ++cursor_;
    }
    return current;
} // 取出当前token并前进

int TokenStream::size() const { return tokens_.size(); } // 总数

void TokenStream::push(Token &&token) { tokens_.push_back(std::move(token)); } // 输入token
